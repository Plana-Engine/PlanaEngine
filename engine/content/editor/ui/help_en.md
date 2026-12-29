# Getting started

Plana Engine is an engine where people and AI make a game together in the same Editor.
What a person changed and what the AI changed land in the same history and are undone the same way.

## First things to try
- Open a scene in File > Load Scene..., by its picture and file path.
  The scenes of your games in other folders are listed there too.
- Run the game with {keys:play_pause} or the play button at the top.
- {keys:stop} stops it and brings back the world as it was when you pressed play.
- Save what you changed with {keys:save_scene}.

## When you cannot find something
- Press {keys:search_commands} and type a name to find any menu command and run it.
- Hold the mouse over a button to see what it does and its shortcut.
- Change the shortcuts and the Editor language in Edit > Editor Preferences...

# The window

- Viewport: the game view in the middle.
  A green border means playing, an orange one paused.
- Outliner: the entities of the scene.
  The eye icon hides and shows them, in the game too.
  The arrow keys move the selection after a click on the list, and {keys:select_all} selects everything in it.
  {keys:copy_selected} and {keys:paste_copied} copy entities, also into another scene.
- Details: edits the component values of the selected entity.
- Env.
  Mixer: sets everything that lights the open scene in one place, such as the sun, sky, fog and toon shading, and is saved with the scene.
  Exposure, screen effects and depth of field are edited in Details with a camera selected.
- A field that no longer has the value it started with shows an undo button.
  It puts back the prefab's value, or the default.
- Values that rarely change are inside the folded Advanced row.
  A search finds folded values too.
- Project Settings: values all scenes share, such as rendering, input and physics, saved to the files in the `tuning` folder.
  Open it with Edit > Project Settings ({keys:open_project_settings}) and pick a category on the left.
  A search looks in every category, and picking a category narrows it down.
  In Input every action shows its keyboard and mouse keys and its gamepad buttons in two boxes.
  Press + and then a key or button to add it to the right box.
  To remove a key or to add the left mouse button, type in the box (`Space, Mouse Left`); the same goes for the Esc key.
  Unsaved values have a *, and the Discard button puts back the values of the file.
  For a new input action, ask the AI or write it into the file in the `tuning` folder.
- AI Chat: gives work to the AI.
- Content Browser: drag prefabs from it into the viewport.
- A right click in the Outliner or the Content Browser lists what can be done with that item.
- Output Log: the log of the engine and the game.
- Changes: shows what is not saved yet, to save or discard one by one.
- Timeline: plays the cutscenes of the scene while you edit, and records what you play to rewind to any moment.
- Profiler: shows how long each frame took.

Open a closed panel again from the Window menu.

# Moving the camera

- Hold the right mouse button in the viewport and move the mouse to look around.
- Hold the right mouse button and fly with W, A, S and D.
  E goes up, Q goes down and Shift is faster.
  The mouse wheel changes the fly speed meanwhile.
- The mouse wheel moves the camera forward and back.
- Hold the middle mouse button and move the mouse to slide the camera without turning it.
- Hold Alt and the left mouse button and move the mouse to turn around the selected entity.
  With nothing selected, the camera turns around what the middle of the view shows.
- {keys:focus_selection} moves the camera to the selected entity.
- {keys:immersive} shows only the game view, full screen.
  Press it again to come back to the Editor.

## Pictures and recordings
- {keys:capture_viewport} or the camera button in the toolbar saves the game view as a picture.
  It is also copied to the clipboard, ready to paste into a messenger.
- {keys:record_viewport} or the video button starts a recording, and pressing it again stops it.
  A recording is up to 30 seconds long and has the sound of the game.
- Saved pictures and videos also hold the scene, the camera, the input and the log.
  Record something odd, tell the AI where the file is and at which second it happens, and the AI replays the same play to find the cause.
- The status bar at the bottom shows where the file was saved.
- Print Screen saves the whole Editor window.

## Visualization modes
- {keys:view_lit} is the normal view, {keys:view_wireframe} the wireframe, {keys:view_unlit} the colors without lighting.
- {keys:next_visualization} goes to the next mode.
  The whole list is in View > Visualization Mode.
- {keys:toggle_debug_draw} shows and hides debug drawing such as colliders and skeletons.

# Editing entities

- Click in the viewport or the Outliner to select.
- {keys:gizmo_move} switches to the move handles, {keys:gizmo_rotate} to rotate, {keys:gizmo_scale} to scale.
- Holding Ctrl while you drag a handle turns snapping the other way.
- {keys:duplicate_selected} duplicates, {keys:delete_selected} deletes, {keys:rename_selected} renames.
- Make new entities from the Create menu.
- Add components with the + Add Component button in Details.
- A field that links to another entity, such as Focus Target, shows its name.
  Click the name to pick from a list, or the pipette and then the entity in the viewport.
- With several entities selected, an edit in Details changes all of them.
  Typing one axis leaves each entity's other axes as they are.
- Tab goes to the next field and Shift+Tab to the one before.

## Colors and curves
- Click a color in Details, Env.
  Mixer or Project Settings to open the color picker at the bottom.
- Click the picture of a particle curve or gradient to drag its keys.
  Click an empty place to add a key, and remove the picked one with the Remove key button.
- One undo takes back one drag.

## Undo
{keys:undo} undoes the latest edit, even one the AI made.
{keys:redo} applies it again.

## Prefabs
- A prefab is a group of entities you place in many spots.
- Select an entity and use Edit > Make Prefab... to turn it into a prefab file.

# Playing and rewinding

- {keys:play_pause} plays and pauses.
- {keys:stop} stops and goes back to the world before playing.
  Edits you have not saved stay.
- {keys:step} goes one tick forward, {keys:step_back} one tick back.
- {keys:play_slower} and {keys:play_faster} change the play speed.
- Pause and drag the ruler of the Timeline to rewind to that moment.

## Looking at cutscenes
- Open the Timeline while the game is not playing: the camera shots, animations, lights and sounds of the scene's cutscene are its tracks.
  With several cutscenes, select the entity with the `SequencePlayer` to pick one.
- Drag the ruler and the viewport shows that moment at once.
  The play button of the Timeline goes on from there, with sound.
  The game does not start.
- Turn the camera button off to fly around freely instead of looking through the cutscene camera.
- {keys:stop} stops and puts the scene back as it was.
- Cameras, body motion and lights look the same however you reach a moment.
  Hair and cloth come from the swinging before it, so they start from rest at every jump.

## Giving keys to the game
Click the viewport and the game takes the keys.
While it does, every key, F1 and Esc too, is the game's, and the Editor takes only these:

- {keys:release_game_input} takes the input back to the Editor
- {keys:play_pause_in_game} pauses
- {keys:stop} stops
- {keys:immersive} turns full screen on and off

# Importing assets

- Drop model, image and sound files on the Editor window, or use File > Import...
- Importing a model also makes a prefab, which you can drag from the Content Browser.
- Files you change in the game folder take effect while the Editor runs.
- If a changed file does not show up, {keys:reload_all} reads everything again.

# Making things with the AI

- Pick an agent in AI Chat, press Connect, and write what you want in your own words.
- An Editor started from the engine's repository connects by itself.
- The AI knows the open scene and the selected entity, so "make this a bit brighter" works.
- Give the AI a design document, picture, video (without its sound) or other file with + File, by dropping it on AI Chat, or with Ctrl+V (screenshots too).
- When something looks wrong while you play, stopping and asking right away is the fastest way.
- When the AI asks for permission, answer with the buttons in the chat.
- Changes shows what the AI changed and has not saved, and discards it one entity at a time.
- {keys:new_ai_chat} starts a new conversation, and asks before it ends the one you have.

## An AI that works outside the Editor
- An AI outside the Editor, such as Claude Code, starts an engine without a window when no other one is free.
- That engine ends by itself after 15 minutes without use, and starts again when the AI needs it.
- Type the minutes in Edit > Editor Preferences...
  With 0 it stays until you close the AI.

# Saving and preferences

- {keys:save_scene} saves the scene and the tuning values you changed to the game folder.
- Entities and fields that are not saved have a *, and fields the AI changed last have * AI.
- In Changes, save one entity by itself, or press Discard to bring back its saved state.
- When something is not saved, the Editor asks before it closes or opens another scene.
- To save under another name, use File > Save Scene As...
- The keys of a game are in its tuning/input_bindings.json, apart from the Editor shortcuts.

## Changing the language and shortcuts
- Open it with Edit > Editor Preferences... or {keys:open_preferences}.
- A picked language shows at once, without a restart.
  Component and field names stay English, because code and the AI use the same names.
- Click the key button of a shortcut and press the new key.
  Esc cancels.
- If another shortcut had that key, it loses it, and the line at the bottom of the window says so.
- Preferences are saved only for your account on this computer, not in the game project.

# When something goes wrong

- If the Editor does not react to keys, the game is taking the input. {keys:release_game_input} takes it back.
- Errors are red in the Output Log.
  Ask in AI Chat, and the AI reads the log itself.
- Print Screen saves the screen to the captures folder and the clipboard.
