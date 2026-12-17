# Maschine+ controls as a Push 3

The mapping of [maschine-push3-mapping.pdf](maschine-push3-mapping.pdf) on top of the Push 3 emulation: the Maschine+ sends Push 3
messages, and Live's Push script does the rest (modes, clips, devices, confirmations, LED states). Where the Push
has no counterpart, the control shows "not supported" in the band below the Push screen and sends nothing.

The Maschine+ display shows the Push screen (960x160) in rows 56-215. The bands above and below show:

- above: pad mode, 8x8 quadrant with its rows/columns (tracks/scenes in Session), jog and strip modes, SHIFT and
  held modifiers
- below: what held or latched controls do now (repeat rates, scene launch, 8x8 overview, SHIFT shortcuts), and
  messages

SHIFT belongs to the Maschine+. A Shift mapping below that is another Push button sends that button. Push's own
Shift goes to Live when SHIFT is held and a control has no Shift mapping of its own (knobs: fine adjustment, jog,
screen buttons, 4-D press) or the mapping says "Push Shift +".

## Buttons

| Maschine+ | Tap | SHIFT + |
|---|---|---|
| CHANNEL | Mix (track mix) | Master track |
| PLUG-IN | Device | Swap (hot-swap) |
| ARRANGER | Session screen | *Arrangement view: not supported* |
| MIXER | Mix | Master track |
| BROWSER | Add (browse) | Swap (hot-swap) |
| SAMPLING | Clip | Convert |
| PAGE LEFT / RIGHT | Page left / right | Push Shift + left / right arrow (8 tracks) |
| FILE | Sets; hold 2 s: power off dialog (B8 or 4-D press: power off; B5 or any other button: cancel; closes after 15 s) | Save |
| SETTINGS | Setup | *Help: not supported* |
| AUTO | Automate | Push Shift + Automate (re-enable automation) |
| MACRO | *not supported* | *not supported* |
| VOLUME | jog: master volume (latch; press again to leave) | *track volume: not supported* |
| SWING | jog: swing (latch) | *clip nudge: not supported* |
| TEMPO | jog: tempo (latch); SHIFT + turn: fine tempo | same |
| NOTE REPEAT | Repeat (hold: rates on A-H) | rates on A-H, latched (Repeat held) |
| LOCK | Lock | Lock |
| PITCH | strip: pitch bend | centre pitch bend |
| MOD | strip: modulation (CC 1) | modulation 0 |
| PERFORM | strip: Push touch strip (Live's assignment) | *assign: not supported* |
| NOTES | *clip scrub: not supported* | *loop position: not supported* |
| RESTART | play from the start marker | *loop on/off: not supported* (no Loop button on Push 3) |
| ERASE | Delete (modifier) | *clear envelope: not supported* |
| TAP | Tap tempo | Metronome |
| FOLLOW | *not supported* | *grid: not supported* |
| PLAY | Play / stop | Push Shift + Play |
| REC | Record (session) | Push Shift + Record (arrangement) |
| STOP | stop (Play, if playing) | Push Shift + Stop Clip (stop all clips) |
| FIXED VEL | Accent | *16 velocities: not supported* |
| PAD MODE | Layout (at release); hold: 8x8 overview | 8x8 overview, latched |
| KEYBOARD | Note | Scale |
| CHORDS | *not supported* | *not supported* |
| STEP | Layout (pads: Step quadrant) | *step resolution: not supported* |
| SCENE | Session (at release); hold: A-H launch scenes | A-H launch scenes, latched |
| PATTERN | Clip | New |
| EVENTS | Clip | Quantize |
| VARIATION | *not supported* | Undo |
| DUPLICATE | Duplicate (modifier) | Double loop |
| SELECT | Select (modifier) | *rename: not supported* |
| SOLO | Solo (modifier) | *arm: not supported* |
| MUTE | Mute (modifier) | Stop Clip (modifier) |

- **A-H**: track select (Push's buttons below its display), lit in track colours. SHIFT, SCENE held or latched:
  scene launch 1-8. NOTE REPEAT held or latched: repeat rates (1/4, 1/4T, 1/8, 1/8T, 1/16, 1/16T, 1/32, 1/32T). With
  one of ERASE, DUPLICATE, SELECT, SOLO, MUTE held: that modifier on the track. With two or more: ignored, with a
  message.
- **Screen buttons 1-8**: Push's buttons above its display (device chain, mix pages, clip and browse actions, scale
  settings, as Live labels them).
- **Knobs 1-8**: Push's encoders, touch included.
- **4-D encoder**: turn: jog wheel (or the latched volume/swing/tempo); press: jog press; tilt: arrows; SHIFT + tilt:
  the 8x8 quadrant.

## Pads

The pads are one quarter (4x4) of Push's 8x8 grid. Each of Session, Notes and Step keeps its own quarter: Session
top left, Notes bottom left, Step top left at first. The pad mode follows Live (it lights Session or Note);
STEP marks the notes grid as Step until KEYBOARD.

- SHIFT + 4-D tilt moves the quarter, without wrapping.
- Hold PAD MODE (250 ms, or as soon as a pad is hit) or SHIFT + PAD MODE: the bottom left pads are a map of the
  grid's quarters: 5 top left, 6 top right, 1 bottom left, 2 bottom right. The current quarter is white, the others
  dim; the other pads are off and do nothing. LOCK closes a latched overview.
- Pad colours are Live's, in the nearest Maschine colour; pulsing and blinking colours flash.
- A note off always goes to the note its pad started. Changing quarter releases held notes.
- Pressure: polyphonic aftertouch.
- SHIFT + pad (no notes): 1 Undo, 2 Redo, 3 / 4 left / right arrow, 5 Quantize, 15 / 16 octave down / up; 6-14 not
  supported.

## Not in Push 3, so not here

Arrangement view, help, device macros and on/off, loop, follow, grid, 16 velocities, chord mode, step resolution,
variation, rename, arm modifier, clear envelope/notes/automation, copy/paste, nudge, semitone steps, clip scrub,
strip assignment. Lane and time banks in Step are the Push's own (its arrows and pages).
