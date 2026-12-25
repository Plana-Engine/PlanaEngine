# After "git merge" with #1151 in it: moves A's two lines to their new places.
import subprocess
g=lambda *a:subprocess.run(['git',*a],check=True)
g('checkout','--theirs','engine/agent/src/EditorCommandRegistry.cpp'); g('rm','-q','--cached','tools/editor/src/EditorSessionPanels.cpp')
import os; os.path.exists('tools/editor/src/EditorSessionPanels.cpp') and os.remove('tools/editor/src/EditorSessionPanels.cpp')
def ed(p,a,b):
    s=open(p,encoding='utf8',newline='').read(); assert s.count(a)==1,p; open(p,'w',encoding='utf8',newline='').write(s.replace(a,b)); g('add',p)
ed('engine/agent/src/MaterialCommands.cpp','emissive [r,g,b], metallic','emissive_nits [r,g,b], metallic')
ed('tools/editor/src/OutlinerPanel.cpp','WorldRef.Has<world::PointLightComponent>(Entity) || WorldRef.Has<world::SpotLightComponent>(Entity)) {','WorldRef.Has<world::PointLightComponent>(Entity) || WorldRef.Has<world::RectLightComponent>(Entity) ||\n        WorldRef.Has<world::SpotLightComponent>(Entity)) {')
g('add','engine/agent/src/EditorCommandRegistry.cpp')
