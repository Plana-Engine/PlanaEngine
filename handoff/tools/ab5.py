import sys; sys.path.insert(0,"scratch"); from ablate import run,P
VI=("uint Mode = Globals.VisualizationMode;","uint Mode = VisualizationModeLit;")
NM=("bool NeutralMaterial = Globals.VisualizationMode == VisualizationModeLightingOnly ||\n                           Globals.VisualizationMode == VisualizationModeDetailLighting;","bool NeutralMaterial = false;")
GI=("BlendGiIrradiance(Globals, Input.CameraRelativePosition, N, V, Irradiance * IblIntensity)","(Irradiance * IblIntensity)")
run("turn once",{}); run("turn once no debug",{P:[VI,NM]}); run("  rect peak no debug",{P:[GI,VI,NM]})
