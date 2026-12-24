# cook.sh wet dirt wear
K=engine://models/modular_urban_apartments_facade
cat > scratch/plaster/plaster.material.json <<J
{"schema_version":1,"base_color":[1,1,1,1],"roughness":1.0,"metallic":0.0,"double_sided":true,"custom_params":[$1,$2,$3,0.0],"custom_shader":"engine://shaders/LayeredSurface.slang","custom_texture":"engine://textures/layer_noise","albedo_texture":"$K/tex_13_albedo","normal_texture":"$K/tex_12_normal","orm_texture":"$K/orm_mat_4"}
J
build/windows-release/bin/plana_cooker.exe --input scratch/plaster/plaster.material.json --output content/cooked --prefix $K/mat_4 --json | grep -i "ok\|skip\|error"
