#pragma once

// Script control surface: a command file next to the game exe, so a script
// (the Claude game-drive toolkit) can do what the menu does without clicks.
//
//   <Win64>\opendojo.cmd      one command per line; read and renamed to
//                             opendojo.cmd.done (polled every ~0.5 s)
//   <Win64>\opendojo.reply    rewritten after each command: "#<seq> <cmd>"
//                             then the reply lines, last line "end"
//   <Win64>\opendojo.release  created by the script to end a hold early
//
// Commands:
//   ping
//   status                    practice?, P1/P2 character, animation id/frame,
//                             slot kinds and move-list ids
//   load <file> [replace|append]   load a drill (relative = opendojo\ dir)
//   movelist <slot 1-8> <id>  put a move-list entry in a slot
//   hold <ms>                 freeze the game now (sleeps in Present)
//   hold_at <p1|p2|cpu> <frame> [anim_id|any] [ms]
//                             arm a one-shot freeze for when that player's
//                             animation_frame reaches <frame> (and, if
//                             given, its animation_id matches)
//   hold_off                  disarm hold_at
//   trace <p1|p2|cpu> <presents>   append "anim_id frame" per Present
//
// A freeze blocks the render thread in Present; the game thread stalls a
// frame or two later, so memory (bones) stays put while a reader (CE) runs.
// Player offsets (animation_frame +0x390, animation_id +0x550) are Irony's
// T8 offsets; check them with `trace` after a game patch.

namespace opendojo::control {

// Call once per Present (in and out of practice). Cheap: one attribute
// probe every 30 calls plus the armed hold check.
void tick();

}  // namespace opendojo::control
