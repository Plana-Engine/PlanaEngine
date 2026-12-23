#pragma once

// Shop: offers bought with coins. The number of coins runs to its new value, and the offer that was bought bounces.

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct ShopOfferComponent {
    u32 Order = 0;
    core::StringId Kind;
    u32 Price = 0;
    u32 Owned = 0;
    u32 Buys = 0;
    bool Best = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WalletComponent {
    u32 Coins = 0;
    u32 Gift = 0;
    f32 CountSec = 0.4f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ShopOfferItem {
    std::string NameKey;
    std::string Picture;
    std::string Price;
    u32 Owned = 0;
    bool HasSome = false;
    bool TooDear = false;
    bool Best = false;
    u32 Buys = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ShopResource {
    static constexpr std::string_view ResourceName = "Shop";

    std::vector<ShopOfferItem> Offers;
    f32 CoinsShown = -1.0f;
    f32 CoinsPerSec = 0.0f;
    std::string Coins;
    u32 CoinPlays = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterShopComponents(gameplay::GameComponentRegistrar& Components);
void RegisterShopSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
