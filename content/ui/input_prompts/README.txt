Input prompt icons: keyboard keys, mouse buttons and gamepad buttons (Xbox, PlayStation and Switch; gamepads of
an unknown family use the Xbox images), 128x128 PNG, cooked to engine://ui/input_prompts/<device>/<name>.
Drawn by the engine itself: scripts/content/generate_input_prompt_icons.py writes every file here (labels in the engine's
Nanum Gothic font). Same license as the engine; no third-party art.
File names are the snake_case KeyCode names (keyboard/left_shift, mouse/left, xbox/south) that
platform::InputPromptParams' engine defaults point at. To change a shape, edit the script and run it again.
