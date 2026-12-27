//! What the bindings of a node name: a field of the game, and the field of the node that shows it.

use std::sync::LazyLock;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue};
use plana_core::string_id::StringId;

/// The item of the list row that a node is in.
pub static LIST_ITEM: LazyLock<StringId> = LazyLock::new(|| StringId::new("item"));

/// "Resource.Field", "item" or "item.Field".
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct UiBindSource {
    pub resource: StringId,
    /// Empty for the whole item.
    pub field: String,
}

impl UiBindSource {
    pub fn is_item(&self) -> bool {
        self.resource == *LIST_ITEM
    }
}

impl std::fmt::Display for UiBindSource {
    fn fmt(&self, formatter: &mut std::fmt::Formatter) -> std::fmt::Result {
        formatter.write_str(self.resource.text())?;
        if !self.field.is_empty() {
            write!(formatter, ".{}", self.field)?;
        }
        Ok(())
    }
}

impl FieldValue for UiBindSource {
    const KIND: FieldKind = FieldKind::String;
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self.to_string())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        let Some(text) = value.as_str() else {
            bail!(r#"expected a source such as "InteractionPrompt.Text" or "item.Name""#);
        };
        let (resource, field) = match text.split_once('.') {
            Some((resource, field)) => (resource, Some(field)),
            None => (text, None),
        };
        let is_known_form = match field {
            Some(field) => !resource.is_empty() && !field.is_empty() && !field.contains('.'),
            None => resource == LIST_ITEM.text(),
        };
        if !is_known_form {
            bail!(r#"'{text}' is not a source: "Resource.field", "item" or "item.field""#);
        }
        Ok(Self {
            resource: StringId::new(resource),
            field: field.unwrap_or_default().to_owned(),
        })
    }
}

/// The field of a node that a binding writes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum UiBindTarget {
    /// The value of a {name} place in the text.
    TextArg(String),
    TextKey,
    TextStyle,
    PanelStyle,
    ButtonStyle,
    Image,
    Visibility,
    WorldAnchor,
    CheckboxChecked,
    SliderValue,
    SliderEndless,
    DropdownSelected,
    TextInputText,
    NodeLeft,
    NodeTop,
    NodeWidth,
    NodeHeight,
    NodeDisplay,
    ButtonDisabled,
    DragPayload,
    Texture,
    Drawing,
    TransformTranslation,
    TransformScale,
    TransformRotation,
    Opacity,
    AnimationReplayTrigger,
    TextVisibleRatio,
    RadialFraction,
}

static NAMED_TARGETS: [(UiBindTarget, &str); 28] = [
    (UiBindTarget::TextKey, "Text.Key"),
    (UiBindTarget::TextStyle, "Text.Style"),
    (UiBindTarget::PanelStyle, "Panel.Style"),
    (UiBindTarget::ButtonStyle, "Button.Style"),
    (UiBindTarget::Image, "ImageNode.Image"),
    (UiBindTarget::Visibility, "Visibility.Value"),
    (UiBindTarget::WorldAnchor, "UiWorldAnchor.Position"),
    (UiBindTarget::CheckboxChecked, "Checkbox.Checked"),
    (UiBindTarget::SliderValue, "Slider.Value"),
    (UiBindTarget::SliderEndless, "Slider.Endless"),
    (UiBindTarget::DropdownSelected, "Dropdown.Selected"),
    (UiBindTarget::TextInputText, "TextInput.Text"),
    (UiBindTarget::NodeLeft, "Node.Left"),
    (UiBindTarget::NodeTop, "Node.Top"),
    (UiBindTarget::NodeWidth, "Node.Width"),
    (UiBindTarget::NodeHeight, "Node.Height"),
    (UiBindTarget::NodeDisplay, "Node.Display"),
    (UiBindTarget::ButtonDisabled, "Button.Disabled"),
    (UiBindTarget::DragPayload, "DragSource.Payload"),
    (UiBindTarget::Texture, "TextureNode.Texture"),
    (UiBindTarget::Drawing, "DrawingNode.Drawing"),
    (
        UiBindTarget::TransformTranslation,
        "UiTransform.TranslationPixels",
    ),
    (UiBindTarget::TransformScale, "UiTransform.Scale"),
    (UiBindTarget::TransformRotation, "UiTransform.Rotation"),
    (UiBindTarget::Opacity, "UiOpacity.Value"),
    (
        UiBindTarget::AnimationReplayTrigger,
        "UiAnimation.ReplayTrigger",
    ),
    (UiBindTarget::TextVisibleRatio, "TextLayout.VisibleRatio"),
    (UiBindTarget::RadialFraction, "UiRadialFill.Fraction"),
];
const TEXT_ARG_PREFIX: &str = "Text.Args.";

impl std::fmt::Display for UiBindTarget {
    fn fmt(&self, formatter: &mut std::fmt::Formatter) -> std::fmt::Result {
        if let Self::TextArg(name) = self {
            return write!(formatter, "{TEXT_ARG_PREFIX}{name}");
        }
        let named = NAMED_TARGETS.iter().find(|(target, _)| target == self);
        formatter.write_str(named.expect("NAMED_TARGETS has every target").1)
    }
}

impl std::str::FromStr for UiBindTarget {
    type Err = plana_core::error::Error;
    fn from_str(text: &str) -> Result<Self> {
        if let Some(name) = text.strip_prefix(TEXT_ARG_PREFIX)
            && !name.is_empty()
        {
            return Ok(Self::TextArg(name.to_owned()));
        }
        if let Some((target, _)) = NAMED_TARGETS.iter().find(|(_, name)| *name == text) {
            return Ok(target.clone());
        }
        let names: Vec<_> = NAMED_TARGETS.iter().map(|(_, name)| *name).collect();
        bail!(
            "'{text}' is not a target: {TEXT_ARG_PREFIX}<name>, {}",
            names.join(", ")
        )
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UiBinding {
    pub to: UiBindTarget,
    pub from: UiBindSource,
}

impl FieldValue for UiBinding {
    const KIND: FieldKind = FieldKind::Object;
    fn to_json(&self, filter: FieldFilter) -> Json {
        json_object! { "To": self.to.to_string(), "From": self.from.to_json(filter) }
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        let (Some(to), true, 2) = (
            value.get("To").as_str(),
            value.contains("From"),
            value.members().len(),
        ) else {
            bail!(r#"expected {{"To": "Text.Args.Ammo", "From": "PlayerAmmo.Current"}}"#);
        };
        Ok(Self {
            to: to.parse()?,
            from: UiBindSource::from_json(value.get("From"), filter)?,
        })
    }
}
