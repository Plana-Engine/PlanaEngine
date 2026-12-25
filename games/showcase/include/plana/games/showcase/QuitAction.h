#pragma once

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

void RegisterQuitActionComponents(gameplay::GameComponentRegistrar& Components);
void RegisterQuitActionSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
