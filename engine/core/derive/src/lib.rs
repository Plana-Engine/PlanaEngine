//! `#[derive(Reflect)]`, `#[derive(Component)]`, `#[derive(Resource)]`, `#[derive(NamedEnum)]` and
//! `#[derive(SystemParam)]`.

use proc_macro::TokenStream;
use proc_macro2::{Group, TokenStream as Tokens, TokenTree};
use quote::{ToTokens, format_ident, quote};
use syn::ext::IdentExt;
use syn::punctuated::Punctuated;
use syn::{
    Attribute, Data, DataStruct, DeriveInput, Error, Expr, ExprLit, Field, Fields, GenericParam,
    Ident, Lifetime, Lit, Meta, MetaNameValue, Path, Result, Token, Type, parse_macro_input,
};

#[proc_macro_derive(Reflect, attributes(component, field))]
pub fn derive_reflect(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), reflect)
}

#[proc_macro_derive(Component, attributes(component))]
pub fn derive_component(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), component)
}

#[proc_macro_derive(Resource, attributes(resource))]
pub fn derive_resource(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), resource)
}

/// `#[named_enum(snake_case)]` writes `PutOff` as "put_off".
#[proc_macro_derive(NamedEnum, attributes(named_enum))]
pub fn derive_named_enum(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), named_enum)
}

/// The buttons of a game: `ThrowBall` is "throw_ball" in input_bindings.
#[proc_macro_derive(InputActions)]
pub fn derive_input_actions(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), |input| {
        input_names(input, "InputActions")
    })
}

/// The same for the names of axes.
#[proc_macro_derive(InputAxes)]
pub fn derive_input_axes(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), |input| {
        input_names(input, "InputAxes")
    })
}

/// For a struct with one lifetime whose fields are all system parameters.
#[proc_macro_derive(SystemParam, attributes(system_param))]
pub fn derive_system_param(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), system_param)
}

/// What a screen shows; also derives `Reflect`.
#[proc_macro_derive(ViewModel)]
pub fn derive_view_model(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), view_model)
}

/// What the controls of a screen ask the game for: `SelectItem` of `BagAction` is "bag.select_item" in a `.ui.json`.
#[proc_macro_derive(UiActions)]
pub fn derive_ui_actions(input: TokenStream) -> TokenStream {
    expand(&parse_macro_input!(input as DeriveInput), ui_actions)
}

fn expand(input: &DeriveInput, make: fn(&DeriveInput) -> Result<Tokens>) -> TokenStream {
    make(input)
        .unwrap_or_else(|error| error.to_compile_error())
        .into()
}

fn doc_text(attributes: &[Attribute]) -> String {
    let mut lines = Vec::new();
    for attribute in attributes
        .iter()
        .filter(|attribute| attribute.path().is_ident("doc"))
    {
        if let Meta::NameValue(pair) = &attribute.meta
            && let Expr::Lit(ExprLit {
                lit: Lit::Str(text),
                ..
            }) = &pair.value
        {
            lines.push(text.value().trim().to_owned());
        }
    }
    lines.join(" ").trim().to_owned()
}

fn settings(attributes: &[Attribute], name: &str) -> Result<Vec<Meta>> {
    let mut found = Vec::new();
    for attribute in attributes
        .iter()
        .filter(|attribute| attribute.path().is_ident(name))
    {
        found.extend(attribute.parse_args_with(Punctuated::<Meta, Token![,]>::parse_terminated)?);
    }
    Ok(found)
}

fn paths(meta: &Meta) -> Result<Vec<Path>> {
    Ok(meta
        .require_list()?
        .parse_args_with(Punctuated::<Path, Token![,]>::parse_terminated)?
        .into_iter()
        .collect())
}

fn numbers(meta: &Meta) -> Result<(Expr, Expr)> {
    let list = meta
        .require_list()?
        .parse_args_with(Punctuated::<Expr, Token![,]>::parse_terminated)?;
    match &list.iter().collect::<Vec<_>>()[..] {
        [low, high] => Ok(((*low).clone(), (*high).clone())),
        _ => Err(Error::new_spanned(meta, "expected (low, high)")),
    }
}

/// `replicated`, or `replicated(owner, precision = 0.001)`: whether the owner decides, and the precision.
fn replication(meta: &Meta) -> Result<(bool, Tokens)> {
    let (mut by_owner, mut precision) = (false, quote!(0.0));
    if matches!(meta, Meta::Path(_)) {
        return Ok((by_owner, precision));
    }
    for setting in meta
        .require_list()?
        .parse_args_with(Punctuated::<Meta, Token![,]>::parse_terminated)?
    {
        if setting.path().is_ident("owner") {
            by_owner = true;
        } else if setting.path().is_ident("precision") {
            let value = &setting.require_name_value()?.value;
            precision = quote!(#value);
        } else {
            return Err(unknown(&setting, "`owner` and `precision = 0.001`"));
        }
    }
    Ok((by_owner, precision))
}

/// What a game writes in `#[field(..)]`; the rest is for the engine's own types.
const FIELD_SETTINGS: &str = "`default = 10.0`, `range(0.0, 50.0)`, `at_least = 0.0`, `at_most = 1.0`, `replicated`, \
    `transient` (not in a save), `transient, read_only` (nor can a person edit it)";

/// `known`: the settings that it can be instead.
fn unknown(meta: &Meta, known: &str) -> Error {
    Error::new_spanned(meta, format!("unknown setting; there are {known}"))
}

/// "put_off" for `PutOff`.
fn snake_case(name: &str) -> String {
    let mut snake = String::new();
    for letter in name.chars() {
        if letter.is_uppercase() && !snake.is_empty() {
            snake.push('_');
        }
        snake.extend(letter.to_lowercase());
    }
    snake
}

struct ReflectedField<'a> {
    name: &'a Ident,
    value_type: &'a Type,
    default: Tokens,
    // Assignments to `info`; none for a field that is not reflected.
    info: Option<Tokens>,
    /// The fields of this struct are fields of the outer one, as "field.inner".
    flatten: bool,
    merges: bool,
    /// Of a field that travels between machines.
    precision: Option<Tokens>,
}

fn read_field(field: &Field) -> Result<ReflectedField<'_>> {
    let name = field
        .ident
        .as_ref()
        .ok_or_else(|| Error::new_spanned(field, "a reflected field needs a name"))?;
    let description = doc_text(&field.attrs);
    let mut default = quote!(::core::default::Default::default());
    let mut info = quote!(info.description = #description;);
    let mut skip = false;
    let mut flatten = false;
    let mut merges = false;
    let mut precision = None;
    let settings = settings(&field.attrs, "field")?;
    let find = |wanted: &str| settings.iter().find(|meta| meta.path().is_ident(wanted));
    if let Some(read_only) = find("read_only")
        && find("transient").is_none()
    {
        return Err(Error::new_spanned(
            read_only,
            "a `read_only` field is not in a save: leave `read_only` out of state that has to come back, such as a \
             timer, and write `transient, read_only` for what the game finds anew",
        ));
    }
    for meta in &settings {
        let word = meta.path().require_ident()?.to_string();
        match word.as_str() {
            "default" => {
                let value = &meta.require_name_value()?.value;
                default = quote!(#value);
            }
            "skip" => skip = true,
            "flatten" => flatten = true,
            "keeps_unnamed_entries" => {
                merges = true;
                info.extend(quote!(info.keeps_unnamed_entries = true;));
            }
            "transient" | "read_only" | "required" | "linear_color" | "advanced"
            | "view_option" => {
                let flag = format_ident!("{word}");
                info.extend(quote!(info.flags.#flag = true;));
            }
            "range" => {
                let (low, high) = numbers(meta)?;
                info.extend(quote!(info.minimum = Some(f64::from(#low)); info.maximum = Some(f64::from(#high));));
            }
            "at_least" => {
                let low = &meta.require_name_value()?.value;
                info.extend(quote!(info.minimum = Some(f64::from(#low));));
            }
            "at_most" => {
                let high = &meta.require_name_value()?.value;
                info.extend(quote!(info.maximum = Some(f64::from(#high));));
            }
            "slider" => {
                let (low, high) = numbers(meta)?;
                info.extend(quote!(info.slider = Some((f64::from(#low), f64::from(#high)));));
            }
            "step" => {
                let step = &meta.require_name_value()?.value;
                info.extend(quote!(info.step = #step;));
            }
            "when_set" => {
                let value = &meta.require_name_value()?.value;
                info.extend(quote!(info.value_when_set = Some(crate_::reflect::FieldValue::to_json(&(#value), crate_::reflect::FieldFilter::Saved));));
            }
            "replicated" => {
                let (by_owner, places) = replication(meta)?;
                let decider = if by_owner {
                    quote!(Owner)
                } else {
                    quote!(Host)
                };
                info.extend(
                    quote!(info.replication = Some(crate_::reflect::Replication {
                    decided_by: crate_::reflect::FieldDecider::#decider,
                    precision: #places,
                });),
                );
                precision = Some(places);
            }
            "overrides" => {
                let value = &meta.require_name_value()?.value;
                info.extend(quote!(info.describe_as::<#value>();));
            }
            _ => return Err(unknown(meta, FIELD_SETTINGS)),
        }
    }
    Ok(ReflectedField {
        name,
        value_type: &field.ty,
        default,
        info: (!skip).then_some(info),
        flatten,
        merges,
        precision,
    })
}

#[expect(clippy::too_many_lines)]
fn reflect(input: &DeriveInput) -> Result<Tokens> {
    let name = &input.ident;
    let Data::Struct(data) = &input.data else {
        return Err(Error::new_spanned(
            input,
            "Reflect is for structs; an enum derives NamedEnum",
        ));
    };
    let fields = match &data.fields {
        Fields::Named(fields) => fields
            .named
            .iter()
            .map(read_field)
            .collect::<Result<Vec<_>>>()?,
        Fields::Unit => Vec::new(),
        Fields::Unnamed(_) => {
            return Err(Error::new_spanned(
                input,
                "a reflected struct names its fields",
            ));
        }
    };
    let type_name = name.to_string();
    let description = doc_text(&input.attrs);

    let mut type_info = Tokens::new();
    for meta in settings(&input.attrs, "component")? {
        let word = meta.path().require_ident()?.to_string();
        match word.as_str() {
            "runtime_only" | "root_only" | "fixed_at_spawn" | "saved_in_game" => {
                let flag = format_ident!("{word}");
                type_info.extend(quote!(info.#flag = true;));
            }
            "runtime_of" => type_info.extend(quote!(info.runtime_only = true;)),
            "requires" => {
                let required = paths(&meta)?;
                type_info
                    .extend(quote!(info.required_components = &[#(<#required as crate_::reflect::Reflect>::NAME),*];));
            }
            "conflicts_with" => {
                let other = paths(&meta)?;
                type_info
                    .extend(quote!(info.conflicting_components = &[#(<#other as crate_::reflect::Reflect>::NAME),*];));
            }
            "key" | "by_value" | "authoring_only" | "moves_entity" | "only_by_commands" => {}
            _ => {
                return Err(unknown(
                    &meta,
                    "`requires(Transform)`, `conflicts_with(Other)` and `root_only`",
                ));
            }
        }
    }

    let defaults = fields
        .iter()
        .map(|ReflectedField { name, default, .. }| quote!(#name: #default));
    let seen: Vec<_> = fields.iter().filter(|field| field.info.is_some()).collect();
    let infos = seen.iter().map(|field| {
        let ReflectedField {
            name,
            value_type,
            info,
            ..
        } = field;
        let key = name.unraw().to_string();
        if field.flatten {
            quote!(fields.extend(crate_::reflect::flattened_fields::<#value_type>(#key));)
        } else {
            quote!(fields.push({
                let mut info = crate_::reflect::FieldInfo::of::<#value_type>(#key);
                #info
                info
            });)
        }
    });
    let reads = find_field(
        &seen,
        |ReflectedField { name, .. }| {
            Some(quote!(crate_::reflect::FieldValue::to_json(&self.#name, filter)))
        },
        |name| quote!(self.#name.read_field(index, filter)),
    );
    let counts = find_field(
        &seen,
        |ReflectedField { name, .. }| {
            Some(quote!(crate_::reflect::FieldValue::element_count(&self.#name)))
        },
        |name| quote!(self.#name.count_elements(index)),
    );
    let element_reads = find_field(
        &seen,
        |ReflectedField { name, .. }| {
            Some(quote!(crate_::reflect::FieldValue::element_to_json(&self.#name, element, filter)))
        },
        |name| quote!(self.#name.read_element(index, element, filter)),
    );
    let writes = find_field(
        &seen,
        |ReflectedField { name, merges, .. }| {
            Some(if *merges {
                quote!(crate_::reflect::FieldValue::merge(&mut self.#name, value, filter))
            } else {
                quote!(crate_::reflect::FieldValue::from_json(value, filter).map(|parsed| self.#name = parsed))
            })
        },
        |name| quote!(self.#name.write_field(index, value, filter)),
    );
    let packs = find_field(
        &seen,
        |ReflectedField {
             name, precision, ..
         }| {
            let precision = precision.as_ref()?;
            Some(quote!(crate_::bits::Packed::pack(&self.#name, writer, #precision)))
        },
        |name| quote!(self.#name.pack_field(index, writer)),
    );
    let unpacks = find_field(
        &seen,
        |ReflectedField {
             name, precision, ..
         }| {
            let precision = precision.as_ref()?;
            Some(quote!({
                self.#name = crate_::bits::Packed::unpack(reader, #precision)?;
                Some(())
            }))
        },
        |name| quote!(self.#name.unpack_field(index, reader)),
    );
    Ok(quote! {
        const _: () = {
            use ::plana_core as crate_;
            impl ::core::default::Default for #name {
                fn default() -> Self {
                    Self { #(#defaults),* }
                }
            }
            impl crate_::reflect::Reflect for #name {
                const NAME: &'static str = #type_name;
                fn info() -> &'static crate_::reflect::TypeInfo {
                    static INFO: ::std::sync::OnceLock<crate_::reflect::TypeInfo> = ::std::sync::OnceLock::new();
                    INFO.get_or_init(|| {
                        #[allow(unused_mut)]
                        let mut fields = Vec::new();
                        #(#infos)*
                        #[allow(unused_mut)]
                        let mut info = crate_::reflect::TypeInfo::new(#type_name, #description, fields);
                        #type_info
                        info.finish()
                    })
                }
                #[allow(unused_variables)]
                fn read_field(&self, index: usize, filter: crate_::reflect::FieldFilter) -> crate_::json::Json {
                    #reads
                    panic!("{} has no field {index}", Self::NAME)
                }
                fn count_elements(&self, index: usize) -> usize {
                    #counts
                    panic!("{} has no field {index}", Self::NAME)
                }
                #[allow(unused_variables)]
                fn read_element(&self, index: usize, element: usize, filter: crate_::reflect::FieldFilter) -> crate_::json::Json {
                    #element_reads
                    panic!("{} has no field {index}", Self::NAME)
                }
                #[allow(unused_variables)]
                fn write_field(&mut self, index: usize, value: &crate_::json::Json, filter: crate_::reflect::FieldFilter) -> crate_::error::Result<()> {
                    #writes
                    panic!("{} has no field {index}", Self::NAME)
                }
                #[allow(unused_variables)]
                fn pack_field(&self, index: usize, writer: &mut crate_::bits::BitWriter) {
                    #packs
                    panic!("{} has no replicated field {index}", Self::NAME)
                }
                #[allow(unused_variables, unreachable_code)]
                fn unpack_field(&mut self, index: usize, reader: &mut crate_::bits::BitReader) -> Option<()> {
                    #unpacks
                    panic!("{} has no replicated field {index}", Self::NAME)
                }
            }
            impl crate_::reflect::FieldValue for #name {
                const KIND: crate_::reflect::FieldKind = crate_::reflect::FieldKind::Object;
                fn to_json(&self, filter: crate_::reflect::FieldFilter) -> crate_::json::Json {
                    crate_::reflect::Reflect::to_json(self, filter)
                }
                fn from_json(value: &crate_::json::Json, filter: crate_::reflect::FieldFilter) -> crate_::error::Result<Self> {
                    crate_::reflect::read_whole(value, filter)
                }
                fn merge(&mut self, value: &crate_::json::Json, filter: crate_::reflect::FieldFilter) -> crate_::error::Result<()> {
                    crate_::reflect::Reflect::patch(self, value, filter)
                }
                fn schema() -> crate_::json::Json {
                    <Self as crate_::reflect::Reflect>::info().json_schema()
                }
                fn fit_inside(value: &mut crate_::json::Json) -> bool {
                    value.is_object() && !<Self as crate_::reflect::Reflect>::info().fit_to_limits(value).is_empty()
                }
                fn reflected() -> Option<&'static crate_::reflect::TypeInfo> {
                    Some(<Self as crate_::reflect::Reflect>::info())
                }
            }
        };
    })
}

/// Code that returns `value` of the field at `index`, or goes on when it has none. A flattened struct takes as many
/// indices as it has fields.
fn find_field(
    fields: &[&ReflectedField],
    value: impl Fn(&ReflectedField) -> Option<Tokens>,
    inner: impl Fn(&Ident) -> Tokens,
) -> Tokens {
    let mut code = Tokens::new();
    for run in fields.chunk_by(|left, right| !left.flatten && !right.flatten) {
        if run[0].flatten {
            let (name, value_type) = (run[0].name, run[0].value_type);
            let found = inner(name);
            code.extend(quote! {
                let count = <#value_type as crate_::reflect::Reflect>::info().fields.len();
                if index < count {
                    return #found;
                }
                let index = index - count;
            });
            continue;
        }
        let arms = run.iter().enumerate().filter_map(|(place, field)| {
            let value = value(field)?;
            Some(quote!(#place => return #value,))
        });
        let count = run.len();
        code.extend(quote! {
            match index {
                #(#arms)*
                _ => {}
            }
            let index = index.wrapping_sub(#count);
        });
    }
    code
}

/// Rules of the game could read it, and it would remember what only a frame shows.
fn refuse_view_model(name: &Ident) -> Result<()> {
    if name.to_string().ends_with("ViewModel") {
        return Err(Error::new_spanned(
            name,
            "a ViewModel is neither a resource nor a component: a function makes it for each frame, `types.view_model(bag_view_model)`",
        ));
    }
    Ok(())
}

fn component(input: &DeriveInput) -> Result<Tokens> {
    let name = &input.ident;
    refuse_view_model(name)?;
    let mut key = quote!(crate_::pool::Open);
    let mut runtime_of = quote!(None);
    let mut has_input = false;
    let mut by_value = false;
    let mut authoring_only = false;
    let mut only_by_commands = false;
    let mut owned = false;
    let mut moves_entity = quote!(None);
    for meta in settings(&input.attrs, "component")? {
        let word = meta.path().require_ident()?.to_string();
        match word.as_str() {
            "key" => {
                let value = &meta.require_name_value()?.value;
                key = quote!(#value);
                owned = true;
            }
            "runtime_of" => {
                let value = &meta.require_name_value()?.value;
                runtime_of = quote!(Some(crate_::world::World::register_component::<#value>));
                has_input = true;
            }
            "by_value" => by_value = true,
            "authoring_only" => authoring_only = true,
            "only_by_commands" => only_by_commands = true,
            "moves_entity" => {
                moves_entity = if let Meta::NameValue(pair) = &meta {
                    let is_moving = &pair.value;
                    quote!(Some(#is_moving))
                } else {
                    quote!(Some(|_| true))
                };
            }
            _ => {}
        }
    }
    if name.to_string().ends_with("Runtime") != has_input {
        return Err(Error::new_spanned(
            name,
            "a <Name>Runtime component and `runtime_of = <Name>` go together",
        ));
    }
    if owned && !has_input && !name.to_string().starts_with("Global") {
        return Err(Error::new_spanned(
            name,
            "a component with a key is a <Name>Runtime or a Global<Name>",
        ));
    }
    let write = if by_value {
        quote! {
            type Write<'a> = crate_::pool::Tracked<'a, Self>;
            fn write<'a>(stored: &'a mut Self, change: crate_::pool::Change<'a>) -> Self::Write<'a> {
                crate_::pool::Tracked::new(stored, change)
            }
            fn replace(stored: &mut Self, value: Self, change: crate_::pool::Change) {
                crate_::pool::Tracked::new(stored, change).set(value);
            }
        }
    } else {
        quote! {
            type Write<'a> = &'a mut Self;
            fn write<'a>(stored: &'a mut Self, change: crate_::pool::Change<'a>) -> Self::Write<'a> {
                change.note();
                stored
            }
            fn replace(stored: &mut Self, value: Self, change: crate_::pool::Change) {
                change.note();
                *stored = value;
            }
        }
    };
    let markers = [
        by_value.then(|| quote!(impl crate_::pool::ByValue for #name {})),
        (!authoring_only).then(|| quote!(impl crate_::pool::GameReadable for #name {})),
        (!only_by_commands).then(|| quote!(impl crate_::pool::WritableInPlace for #name {})),
    ];
    let markers = markers.iter().flatten();
    Ok(quote! {
        const _: () = {
            use ::plana_world as crate_;
            impl crate_::pool::Component for #name {
                type Key = #key;
                const OWNED: bool = #owned;
                const RUNTIME_OF: Option<fn(&mut crate_::world::World) -> usize> = #runtime_of;
                const MOVES_ENTITY: Option<fn(&Self) -> bool> = #moves_entity;
                #write
            }
            #(#markers)*
        };
    })
}

const RESOURCE_SETTINGS: &str =
    "`on_scene_load = Reset`, `on_scene_load = Keep` and `tuning = \"name\"`";

fn resource(input: &DeriveInput) -> Result<Tokens> {
    let name = &input.ident;
    refuse_view_model(name)?;
    let mut resource_name = name.to_string();
    let mut key = None;
    let mut on_scene_load = None;
    let mut is_tuning = false;
    for meta in settings(&input.attrs, "resource")? {
        let Meta::NameValue(MetaNameValue { value, .. }) = &meta else {
            return Err(unknown(&meta, RESOURCE_SETTINGS));
        };
        if meta.path().is_ident("key") {
            key = Some(quote!(#value));
        } else if meta.path().is_ident("on_scene_load") {
            on_scene_load = Some(value.clone());
        } else if meta.path().is_ident("tuning") {
            let Expr::Lit(ExprLit {
                lit: Lit::Str(text),
                ..
            }) = value
            else {
                return Err(Error::new_spanned(value, "expected the tuning's name"));
            };
            resource_name = text.value();
            is_tuning = true;
        } else {
            return Err(unknown(&meta, RESOURCE_SETTINGS));
        }
    }
    if usize::from(key.is_some()) + usize::from(on_scene_load.is_some()) + usize::from(is_tuning)
        > 1
    {
        return Err(Error::new_spanned(
            name,
            "a resource has a key, or it is of the game (on_scene_load), or it is a tuning",
        ));
    }
    let key = key.unwrap_or_else(|| {
        if is_tuning {
            quote!(crate_::world::resources::NoOne)
        } else {
            quote!(crate_::pool::Open)
        }
    });
    let kind = if is_tuning {
        quote!(impl crate_::world::Tuning for #name {})
    } else if let Some(on_scene_load) = on_scene_load {
        quote!(impl crate_::world::GameResource for #name {
            const ON_SCENE_LOAD: crate_::world::OnSceneLoad = crate_::world::OnSceneLoad::#on_scene_load;
        })
    } else {
        quote!()
    };
    Ok(quote! {
        const _: () = {
            use ::plana_world as crate_;
            impl crate_::world::Resource for #name {
                const RESOURCE_NAME: &'static str = #resource_name;
                type Key = #key;
            }
            #kind
        };
    })
}

fn input_names(input: &DeriveInput, of: &str) -> Result<Tokens> {
    let of = format_ident!("{of}");
    let name = &input.ident;
    let Data::Enum(data) = &input.data else {
        return Err(Error::new_spanned(input, format!("{of} is for enums")));
    };
    let variants: Vec<_> = data.variants.iter().map(|variant| &variant.ident).collect();
    let names = variants
        .iter()
        .map(|variant| snake_case(&variant.to_string()));
    Ok(quote! {
        impl ::plana_input::actions::#of for #name {
            const ALL: &'static [Self] = &[#(Self::#variants),*];
            fn name(self) -> &'static str {
                match self {
                    #(Self::#variants => #names),*
                }
            }
        }
    })
}

fn named_enum(input: &DeriveInput) -> Result<Tokens> {
    let name = &input.ident;
    let Data::Enum(data) = &input.data else {
        return Err(Error::new_spanned(input, "NamedEnum is for enums"));
    };
    let variants: Vec<_> = data.variants.iter().map(|variant| &variant.ident).collect();
    let mut is_snake_case = false;
    for setting in settings(&input.attrs, "named_enum")? {
        if !setting.path().is_ident("snake_case") {
            return Err(unknown(&setting, "only `snake_case`"));
        }
        is_snake_case = true;
    }
    let names = variants.iter().map(ToString::to_string);
    let names: Vec<_> = if is_snake_case {
        names.map(|name| snake_case(&name)).collect()
    } else {
        names.collect()
    };
    Ok(quote! {
        const _: () = {
            use ::plana_core as crate_;
            impl crate_::reflect::NamedEnum for #name {
                const ALL: &'static [(&'static str, Self)] = &[#((#names, Self::#variants)),*];
            }
            impl crate_::bits::Packed for #name {
                fn pack(&self, writer: &mut crate_::bits::BitWriter, _: f64) {
                    crate_::bits::pack_enum(*self, writer);
                }
                fn unpack(reader: &mut crate_::bits::BitReader, _: f64) -> Option<Self> {
                    crate_::bits::unpack_enum(reader)
                }
            }
            impl crate_::reflect::FieldValue for #name {
                const KIND: crate_::reflect::FieldKind = crate_::reflect::FieldKind::Enum;
                fn to_json(&self, _: crate_::reflect::FieldFilter) -> crate_::json::Json {
                    crate_::json::Json::from(crate_::reflect::NamedEnum::name(*self))
                }
                fn from_json(value: &crate_::json::Json, _: crate_::reflect::FieldFilter) -> crate_::error::Result<Self> {
                    crate_::reflect::read_enum(value)
                }
                fn schema() -> crate_::json::Json {
                    crate_::reflect::enum_schema::<Self>()
                }
                fn enum_names() -> Vec<&'static str> {
                    vec![#(#names),*]
                }
            }
        };
    })
}

fn system_param(input: &DeriveInput) -> Result<Tokens> {
    let name = &input.ident;
    let Data::Struct(DataStruct {
        fields: Fields::Named(fields),
        ..
    }) = &input.data
    else {
        return Err(Error::new_spanned(
            input,
            "SystemParam is for structs with named fields",
        ));
    };
    let lifetime = match &input.generics.params.iter().collect::<Vec<_>>()[..] {
        [GenericParam::Lifetime(only)] => &only.lifetime,
        _ => {
            return Err(Error::new_spanned(
                name,
                "a SystemParam has one lifetime: struct Name<'w>",
            ));
        }
    };
    let mut key = None;
    for meta in settings(&input.attrs, "system_param")? {
        if !meta.path().is_ident("key") {
            return Err(unknown(&meta, "only `key = ..`"));
        }
        key = Some(meta.require_name_value()?.value.clone());
    }
    let (generics, key) = match key {
        Some(key) => (quote!(), quote!(#key)),
        None => (quote!(<Key>), quote!(Key)),
    };
    let names: Vec<_> = fields.named.iter().map(|field| &field.ident).collect();
    let types: Vec<_> = fields.named.iter().map(|field| &field.ty).collect();
    let declared: Vec<_> = types
        .iter()
        .map(|value| with_lifetime(value, lifetime, "'_"))
        .collect();
    let viewed = types
        .iter()
        .map(|value| with_lifetime(value, lifetime, "'view"));
    // Only a struct that writes nothing is also a parameter of a function that makes a ViewModel.
    let view = quote! {
        impl<#lifetime> ::plana_world::view_model::ViewParam for #name<#lifetime>
        where
            #(#types: for<'view> ::plana_world::view_model::ViewParam<Item<'view> = #viewed>),*
        {
            type Item<'view> = #name<'view>;
            fn read(world: &::plana_world::world::World) -> Self::Item<'_> {
                #name { #(#names: <#types as ::plana_world::view_model::ViewParam>::read(world)),* }
            }
        }
    };
    Ok(quote! {
        impl #generics ::plana_world::world::params::SystemParam<#key> for #name<'_> {
            type Item<#lifetime> = #name<#lifetime>;
            fn declare(access: &mut ::plana_world::system::Access) {
                #(<#declared as ::plana_world::world::params::SystemParam<#key>>::declare(access);)*
            }
            fn take<#lifetime>(parts: &mut ::plana_world::world::params::WorldParts<#lifetime>) -> Self::Item<#lifetime> {
                #name { #(#names: <#types as ::plana_world::world::params::SystemParam<#key>>::take(parts)),* }
            }
        }
        #view
    })
}

fn view_model(input: &DeriveInput) -> Result<Tokens> {
    let name = &input.ident;
    if !name.to_string().ends_with("ViewModel") {
        return Err(Error::new_spanned(
            name,
            "the name of a ViewModel ends in ViewModel: BagViewModel",
        ));
    }
    Ok(quote!(impl ::plana_world::view_model::ViewModel for #name {}))
}

fn ui_actions(input: &DeriveInput) -> Result<Tokens> {
    let name = &input.ident;
    let Data::Enum(data) = &input.data else {
        return Err(Error::new_spanned(name, "UiActions is for enums"));
    };
    let text = name.to_string();
    let Some(group) = text
        .strip_suffix("Action")
        .filter(|group| !group.is_empty())
    else {
        return Err(Error::new_spanned(
            name,
            "the name of UI actions ends in Action: BagAction, for \"bag.select_item\"",
        ));
    };
    let mut infos = Vec::new();
    let mut reads = Vec::new();
    for variant in &data.variants {
        let action = format!(
            "{}.{}",
            snake_case(group),
            snake_case(&variant.ident.to_string())
        );
        let case = &variant.ident;
        let types: Vec<_> = match &variant.fields {
            Fields::Unit => Vec::new(),
            Fields::Unnamed(fields) => fields.unnamed.iter().map(|field| &field.ty).collect(),
            Fields::Named(_) => {
                return Err(Error::new_spanned(
                    variant,
                    "what an action takes from its control has no names: SetMusic(f32)",
                ));
            }
        };
        let code = format!("::{name}::{case}");
        infos.push(quote!(::plana_gameplay::ui::UiActionForm {
            name: #action,
            takes: &[#(<#types as ::plana_gameplay::ui::UiActionValue>::PART),*],
            code: concat!(module_path!(), #code),
        }));
        reads.push(if types.is_empty() {
            quote!(#action => Some(Self::#case),)
        } else {
            quote!(#action => Some(Self::#case(#(<#types as ::plana_gameplay::ui::UiActionValue>::read(asked)?),*)),)
        });
    }
    Ok(quote! {
        impl ::plana_gameplay::ui::UiActions for #name {
            const ACTIONS: &'static [::plana_gameplay::ui::UiActionForm] = &[#(#infos),*];
            fn read(action: &str, asked: &::plana_gameplay::ui::UiActionMessage) -> Option<Self> {
                match action {
                    #(#reads)*
                    _ => None,
                }
            }
        }
    })
}

/// `tokens` with another lifetime in place of `from`.
fn with_lifetime(tokens: &Type, from: &Lifetime, to: &str) -> Tokens {
    fn replace(tokens: Tokens, from: &str, to: &Lifetime) -> Tokens {
        let mut result = Tokens::new();
        let mut tokens = tokens.into_iter().peekable();
        while let Some(token) = tokens.next() {
            match token {
                TokenTree::Punct(tick) if tick.as_char() == '\'' => {
                    let is_it =
                        matches!(tokens.peek(), Some(TokenTree::Ident(name)) if name == from);
                    if is_it {
                        tokens.next();
                        to.to_tokens(&mut result);
                    } else {
                        result.extend([TokenTree::Punct(tick)]);
                    }
                }
                TokenTree::Group(group) => {
                    let inner = Group::new(group.delimiter(), replace(group.stream(), from, to));
                    result.extend([TokenTree::Group(inner)]);
                }
                other => result.extend([other]),
            }
        }
        result
    }
    replace(
        tokens.to_token_stream(),
        &from.ident.to_string(),
        &Lifetime::new(to, from.span()),
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    fn error_of(make: fn(&DeriveInput) -> Result<Tokens>, code: &str) -> String {
        make(&syn::parse_str(code).unwrap())
            .unwrap_err()
            .to_string()
    }

    #[test]
    fn a_read_only_field_says_that_a_save_leaves_it_out() {
        let error = error_of(reflect, "struct Pad { #[field(read_only)] wait_sec: f32 }");
        assert!(error.contains("is not in a save"), "{error}");
        let told = "struct Pad { #[field(transient, read_only)] wait_sec: f32 }";
        assert!(reflect(&syn::parse_str(told).unwrap()).is_ok());
    }

    #[test]
    fn an_unknown_setting_is_answered_with_the_known_ones() {
        let field = error_of(reflect, "struct Pad { #[field(saved)] wait_sec: f32 }");
        assert!(field.contains("`default = 10.0`"), "{field}");
        let component = error_of(reflect, "#[component(needs(Transform))] struct Pad {}");
        assert!(component.contains("`requires(Transform)`"), "{component}");
        for wrong in ["saved", "scene_load = Reset"] {
            let code = format!("#[resource({wrong})] struct Score {{}}");
            let resource = error_of(resource, &code);
            assert!(resource.contains("`on_scene_load = Reset`"), "{resource}");
        }
    }
}
