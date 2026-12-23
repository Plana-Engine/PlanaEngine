#include "plana/games/showcase/ui_showcase/Shop.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/ui_showcase/Numbers.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId BuyAction = "ui_showcase.buy"_id;
constexpr core::StringId GiftAction = "ui_showcase.take_gift"_id;

using UpdateShopWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, world::FixedTime>,
    world::Writes<ShopResource, ShopOfferComponent, WalletComponent>>;

std::vector<world::EntityId> SortedOffers(UpdateShopWorld& World) {
    std::vector<world::EntityId> Offers;
    World.Each<ShopOfferComponent>([&](world::EntityId Entity, const ShopOfferComponent& /*Offer*/) {
        Offers.push_back(Entity);
    });
    std::ranges::sort(Offers, {}, [&](world::EntityId Entity) {
        return World.Get<ShopOfferComponent>(Entity).Order;
    });
    return Offers;
}

void RunCoins(ShopResource& Shop, const WalletComponent& Wallet, f32 DeltaSec, bool Changed) {
    const auto Coins = static_cast<f32>(Wallet.Coins);
    if (Shop.CoinsShown < 0.0f || Wallet.CountSec <= 0.0f) {
        Shop.CoinsShown = Coins;
    }
    if (Changed) {
        Shop.CoinsPerSec = std::abs(Coins - Shop.CoinsShown) / Wallet.CountSec;
        ++Shop.CoinPlays;
    }
    const f32 Step = Shop.CoinsPerSec * DeltaSec;
    Shop.CoinsShown += std::clamp(Coins - Shop.CoinsShown, -Step, Step);
    Shop.Coins = WithCommas(static_cast<u32>(std::lround(Shop.CoinsShown)));
}

void UpdateShop(UpdateShopWorld& World) {
    ShopResource& Shop = World.GetResource<ShopResource>();
    const world::EntityId Purse = World.Find<WalletComponent>();
    if (!Purse.IsValid()) {
        return;
    }
    WalletComponent& Wallet = World.Get<WalletComponent>(Purse);
    const std::vector<world::EntityId> Offers = SortedOffers(World);
    const u32 Before = Wallet.Coins;
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == GiftAction) {
            Wallet.Coins += Wallet.Gift;
        } else if (Message.Action == BuyAction && Message.Item.has_value() && *Message.Item < Offers.size()) {
            ShopOfferComponent& Offer = World.Get<ShopOfferComponent>(Offers[*Message.Item]);
            if (Offer.Price <= Wallet.Coins) {
                Wallet.Coins -= Offer.Price;
                ++Offer.Owned;
                ++Offer.Buys;
            }
        }
    }
    RunCoins(Shop, Wallet, World.GetResource<world::FixedTime>().DeltaSec, Wallet.Coins != Before);
    Shop.Offers.clear();
    for (const world::EntityId Entity : Offers) {
        const ShopOfferComponent& Offer = World.Get<ShopOfferComponent>(Entity);
        Shop.Offers.push_back(
            ShopOfferItem{
                .NameKey = std::format("item.{}", Offer.Kind.GetText()),
                .Picture = std::format("game://ui/ui_showcase/items/{}", Offer.Kind.GetText()),
                .Price = WithCommas(Offer.Price),
                .Owned = Offer.Owned,
                .HasSome = Offer.Owned > 0,
                .TooDear = Offer.Price > Wallet.Coins,
                .Best = Offer.Best,
                .Buys = Offer.Buys,
            }
        );
    }
}

}  // namespace

const core::TypeDescriptor& ShopOfferComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ShopOfferComponent>("UI showcase: something the shop sells")
            .Field("Order", &ShopOfferComponent::Order)
            .Field("Kind", &ShopOfferComponent::Kind)
            .Describe("Its text is the key item.<Kind>")
            .Field("Price", &ShopOfferComponent::Price)
            .Field("Owned", &ShopOfferComponent::Owned)
            .Field("Buys", &ShopOfferComponent::Buys)
            .Field("Best", &ShopOfferComponent::Best)
            .Describe("Marked as the best offer")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& WalletComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WalletComponent>("UI showcase: the coins the player has")
            .Field("Coins", &WalletComponent::Coins)
            .Field("Gift", &WalletComponent::Gift)
            .Describe("What the gift button adds")
            .Field("CountSec", &WalletComponent::CountSec)
            .Describe("How long the number shown runs")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ShopOfferItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ShopOfferItem>("UI showcase: an offer, as the screen shows it")
            .Field("NameKey", &ShopOfferItem::NameKey)
            .Field("Picture", &ShopOfferItem::Picture)
            .Field("Price", &ShopOfferItem::Price)
            .Field("Owned", &ShopOfferItem::Owned)
            .Field("HasSome", &ShopOfferItem::HasSome)
            .Field("TooDear", &ShopOfferItem::TooDear)
            .Field("Best", &ShopOfferItem::Best)
            .Field("Buys", &ShopOfferItem::Buys)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ShopResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ShopResource>("UI showcase: the shop as its screen shows it")
            .Field("Offers", &ShopResource::Offers)
            .ReadOnly()
            .Field("CoinsShown", &ShopResource::CoinsShown)
            .Describe("Below 0 before the first tick")
            .ReadOnly()
            .Field("CoinsPerSec", &ShopResource::CoinsPerSec)
            .ReadOnly()
            .Field("Coins", &ShopResource::Coins)
            .ReadOnly()
            .Field("CoinPlays", &ShopResource::CoinPlays)
            .ReadOnly()
            .Build();
    return Descriptor;
}

void RegisterShopComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ShopOfferComponent>();
    Components.RegisterComponent<WalletComponent>();
    Components.RegisterGameResource<ShopResource>();
    Components.RegisterUiAction(BuyAction.GetText());
    Components.RegisterUiAction(GiftAction.GetText());
}

void RegisterShopSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.update_shop", .Stage = world::SystemStage::Gameplay}, UpdateShop);
}

}  // namespace plana::games::showcase
