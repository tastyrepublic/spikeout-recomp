# Hardware fidelity backlog

Where our emulation of the board follows Supermodel rather than known
hardware behavior, and what could make it more faithful. Supermodel is the
reference because it runs the game; these are the places where it guesses,
works around a game, or simplifies. Change one only with evidence (a
datasheet, the firmware's own code, a recording or measurement of a real
board), and keep the old behavior selectable while it is being tested.

## Can be checked against documents

- **Checked: MPC106 PCI bridge** against its user's manual (MPC106UM/AD
  Rev. 2 and the addendum). Byte order: the registers are little-endian,
  and in big-endian mode the byte the CPU puts at `CONFIG_DATA + i` is
  register byte `offset + i` (the manual's worked examples), which is what
  we do. Reset values now come from the manual: Supermodel's (and so our
  old ones) are the same numbers laid out the other way round, halves
  swapped (PICR1 `0xFF000010` read as `0x0010FF00`, MCCR1, ESCR1/2, MCCR2/4,
  PICR2) and single bytes one register off (class code, cache line size,
  ODCR `0xCD` at `0x73`, its `0xB8` "check manual" byte, which is the
  alternate OS-visible register at `0xBA`, ErrEnR1 at `0xC0`). It made no
  difference to Spikeout: its boot code writes every bridge register before
  it reads one back, except the IDs and the revision, and its own writes
  (`0x0FFF0042` to `0xE0`, `0x20` to `0xE8`, the ODCR at `0x73`) match the
  manual's layout. Unknown: the chip's revision ID and MCCR1 bits 16-19
  (configuration pins), both 0.
- **Checked: 603e exceptions and timers** against the 603e user's manual:
  SRR1[16-31] from the MSR with the cause above; on entry the MSR keeps
  ME, IP and ILE, takes LE from ILE and clears the rest; `rfi` restores
  MSR[16-23, 25-27, 30-31]; the trap bit; DEC raising an exception when
  bit 0 goes from 0 to 1, by counting or by a write. The time base and
  decrementer run at the bus clock / 4 (Supermodel scales them per game).
- **Checked: address translation.** The game runs with MSR[IR, DR] on. Its
  BATs map `FE000000`-`FFFFFFFF` and the tile generator's `F1000000` to
  themselves; everything else goes through page tables, which it keeps in
  two halves: instructions at SDR1's `0x740000`, data 128 KB above (its own
  TLB miss handlers, installed over the boot ROM's at `0x1000`-`0x1200`,
  are the 603e manual's with `addis 2` for data). Every valid entry maps a
  page to itself (126 instruction pages; 1,743 data pages up to
  `C2000FFF`), and every data access in the attract mode finds one, so
  treating addresses as physical gives the hardware's results (`gamerun`
  prints the BATs and both tables). Not modelled: the TLBs themselves (64
  entries, 2-way): a model of the data TLB misses about 290 times a frame,
  about 10,000 cycles in the miss handler, under 0.5% of the frame; and
  the referenced/changed bits those handlers set in the tables.

## Needs real-board evidence

- **IRQ acknowledge** through Tilegen register `0x10`: Supermodel clears
  all 8 written bits, MAME only the low 4. Moot for Spikeout: it writes
  `0x6E` once at start-up, when none of the upper bits is pending, and then
  only `0x02`, `0x04` and `0x08`. It never acknowledges `0x01`, which stays
  pending, outside the enable mask (`0x6E`), for the whole run.
- **System register `0x1C`** reads `0xFF` because games "apparently expect"
  it; the real meaning is unknown.
- **IRQ `0x02` at the start of line 383**: assumed from System 24 (Lost
  World needs it); not measured on Model 3.
- **Real3D ping-pong flip** at the line in Tilegen register `0x08`: stands
  in for "the Real3D finished the frame", which really depends on how long
  rendering takes.
- **Real3D DMA** (improved): the data moves at once, but the copy only
  completes (busy bit 7 drops, the IRQ if asked for) after the time the PCI
  bus needs to carry it, one 32-bit word per 33 MHz clock at best; a copy
  started while one is going follows it. Supermodel and MAME complete it at
  once (`--dma-instant`; MAME holds busy 50 µs after a DMA command). This
  is a lower bound: the real engine's rate isn't known. Spikeout copies
  about 27 KB a frame (up to 375 KB while booting) and reads the status
  register about 2.5 times a copy. The completion IRQ is non-maskable
  (`0x100`), as both emulators have it (Supermodel: NMI; MAME: the SCSI
  line, outside the enable mask). The ID command answers Mercury's
  `0x16C311DB` while PCI config space says `0x178611DB` (Supermodel's
  notes: Step 2.x games by AM3 expect this).
- **JTAG**: whether system register bit 7 is really TRST; 3D-RAM boundary
  scan isn't emulated (only BYPASS).
- **Frame loop**: Supermodel runs VBlank until IRQ `0x02` is acknowledged
  (emulator scheduling, not hardware); we don't, and should only if a game
  proves it needs it.
- **Clock** (improved): each basic block costs the cycles a model of the
  603e's dispatch and execution units gives it (`ppc::block_cycles`), not
  a flat 8 a block (Supermodel counts one cycle an instruction at a lower
  clock). Checked against a real board's recording of the attract mode:
  the black load between the title and the first demo room lasts about
  0.25 s there, 0.1 s with this model and 1.5 s with the flat count. Not
  modelled: cache misses, the time device accesses take on the bus,
  results that cross into the next block; all would make it slower, which
  is the way it still differs.

## Clock, sound link and 2D

- **Done:** the RTC runs on the emulated time from a start time the
  frontend gives it (Supermodel returns the host's clock on every read and
  ignores writes), so runs repeat, and the game can set it; 12/24 hours,
  STOP, RESET and 30-second adjust follow the datasheet. BUSY is never
  set and the interrupt output isn't emulated.
- **Done: MIDI IRQ timing** from the port's serial chip (`m3::Usart8251`,
  the uPD71051): IRQ `0x40` is its TxRDY pin, a byte goes out every 320 µs
  and reaches the sound board with that spacing. Evidence: Spikeout
  programs the chip by the 8251 datasheet (reset sequence, mode `0x4E`) and
  turns the transmitter off when its queue is empty, which only makes sense
  if the IRQ is TxRDY. Supermodel raises the IRQ every 1000 cycles at the
  start of VBlank (at most 129) and sends each byte at once; that stays
  as `--midi-burst`. Assumed: CTS held low (MAME); IRQ `0x40` stays
  pending while TxRDY is up, even when acknowledged. Turning the
  transmitter off doesn't stop a byte already written (the 8251's
  behaviour, and the game writes its last byte and turns it off at once:
  holding that byte back left the attract mode's music muted for 3.7 s).
- **Tile generator**: lines are drawn at the start of each display line,
  as Supermodel does; the colour offset's channel order (red in the low
  byte, Supermodel's code against its own comment) is confirmed by a real
  board's recording: the title fades in from a white layer with offset
  `0x00808000`, which is pure red this way and would be pure blue the
  other, and the recording shows red; which
  layer the line mask's first 16 pixels belong to (overscan) is a guess in
  both emulators. Composite is 2D only: black, the layers below the 3D,
  the layers above.

## Real3D (3D)

The software renderer (`m3::Real3dRenderer`) draws the scene in memory at
the end of each frame. It follows Supermodel's New3D engine, compared
frame by frame against Supermodel 0.3a on the attract mode (both from
empty NVRAM, so the demo runs the same):

- **Scene walk:** frustum culling by each node's bounding sphere against
  the viewport's planes (words `0x0C`-`0x13`); level of detail with the
  node fading out past its delete size and two neighbouring levels
  cross-faded; model scale (node word 1) applied to the cull and blend
  radii.
- **Polygons:** one-sided polygons facing away aren't drawn; two-sided
  ones show their back, lit from that side. Texture alpha cuts out texels
  only with the contour bit (alpha test below 32/255) and blends only with
  the polygon's texture-alpha bits; otherwise the texture is opaque. (Our
  first renderer cut out every format-0 texel with its T bit clear, which
  riddled the fighters' skin with holes.) Triangles are clipped against
  the near plane and the view's sides (with a margin), as a GPU does; our
  first renderer clipped only at the near plane and dropped the huge
  triangles that left, which lost ceilings, floors and walls close to the
  camera.
- **Drawing order:** each priority is drawn twice, its ordinary and then
  its high-priority polygons (header 6 bit 4), each from a fresh depth
  buffer: the opaque pass, with a viewport's layered polygons (decals,
  bit 3) after the rest of it, depth scaled by 1 + 1/512 and one per pixel;
  then the translucent polygons into one of two translucency layers (bit
  17). Within a layer the nearest translucent polygon replaces what is
  there, without blending (the chip's translucency is two screen-door
  patterns), so overlapping shadows don't darken each other; an opaque
  pixel clears both layers; at the end one layer blends by its alpha and
  both together mix to an opaque colour.
- **Textures:** bilinear, with mipmaps from the levels stored in texture
  memory, blended between two levels; the level from the polygon's
  texture NP value and its distance, as the hardware does; repeat, clamp
  and mirror per axis.
- **Lighting:** per pixel, from the interpolated normal: sun, ambient,
  fixed shading, specular (smooth: a power of the sun's angle by
  shininess; flat: the reflected sun's z), no upper limit before the
  final colour clamp (Step 2); the spotlight (a screen ellipse with a
  depth range) and the spotlight on fog. Spikeout leaves the spotlight's
  colours at 0 (off) in the attract mode and the first stage.
- Fog per viewport by each polygon's fog intensity (with a fog start
  alone, too). Scroll fog and ambient fog are drawn over the 2D layers
  before the scene (Supermodel's guess at the hardware's rule for which
  viewport supplies them); Spikeout uses scroll fog in most frames.
- Scroll fog with nothing to draw (2026-10-29, the owner: a real cabinet's
  ranking after the staff credits has no orange over it): the credits'
  viewports keep their scroll fog (0.651, orange 255/110/0) through the
  ranking, whose frames have viewports but no models or polygons, and
  Supermodel's rule covers the ranking with it (65%). Now no scroll fog in
  a frame with no polygons; `--fog-over-nothing` (gamerun and the window)
  brings Supermodel's back. Over one player's whole game (attract mode
  from boot, then the bot's run to the end replayed, the software renderer
  every frame) the ranking after the credits is the only place scroll fog
  had been drawn with no polygons.
- Also as Supermodel: normals divided by the node's model scale rather
  than normalized, signed bytes read as (2b + 1) / 255, the translator map
  (colour x 16), inverted textures, microtextures, format 7 without the
  alpha test, translucency layers over the 2D with straight alpha.
- Viewport width (2026-10-28, the owner's report of a line of the 2D at
  the 3D's right edge, which Supermodel doesn't show): the game's whole
  screen viewport is 495.75 wide (word 0x14, 14.2: 1983). It was rounded
  down to 495 pixels and drawn at that scale, so the screen's last column
  never had 3D (4 window pixels at render scale 4). Supermodel scales
  495.75 to the window before it rounds (`(int)(vpWidth * xRatio)`), so
  its scale is 495.75 and it loses less than a window pixel. Now the 3D
  is drawn at the game's scale, 495.75, over every pixel whose centre is
  inside it (all 496), the frustum's right side carried out the quarter
  pixel to the last one. The 4:3 picture moved with it (the old scale
  was 0.15% small: up to 3/4 of a pixel at the right edge; 35% of pixels
  differ a little, 1.3% by more than 24 levels); GPU and software still
  agree as before (208 pixels a frame differing either way). Widescreen
  opens out from there to the whole wide picture, as Supermodel's
  (its viewport is the window's). `--quads` draws quads whole with mean value
  coordinates (Supermodel's optional quad rendering); by default they are
  two triangles, the same picture for flat, linearly mapped quads.

Checked again line by line against Supermodel's New3D (shaders, polygon
header, mesh pass selection, node walk, viewports, frame buffers) on
2026-10-20; three fixes, in both renderers (they share the scene):

- **Texture level, sign:** Supermodel's level is
  `-log2(gl_FragCoord.w^2 * base)`, `gl_FragCoord.w` being 1 / distance,
  so one level coarser each time the distance doubles. We had transcribed
  it with the distance squared instead of its inverse: close-ups took a
  coarser level than Supermodel (a fighter's face in the attract mode at
  level 1 instead of 0, visibly blurred) and far surfaces a finer one. A
  bug, so no switch for the old way.
- **Pass of a polygon with one discard bit:** it is half as opaque, but
  only the header's transparency bit and node alpha send a polygon to the
  translucency layers (Supermodel's `Mesh::Render`); we also sent the
  half-opaque ones.
- **Fade without a four-level LOD table:** used as it is; Supermodel
  snaps a fade to 0 or 1 within 1/32 of them only for four-level tables.

Found on 2026-10-21, comparing the character select screen with a
Supermodel build (commit 77d28ee, the release in use) whose shader wrote each
pixel's texture level, then its texture coordinates, then its raw texture
colour, frame-matched by Spike's outline:

- **Texture level, two too coarse:** levels and coordinates matched
  Supermodel exactly, but the colours did not. Our quick log2 (both
  renderers) took the float's exponent less 127 where its polynomial already
  adds 1, so every log2 was 1 too high and every texture level 2 too coarse:
  posters, trees and small lettering blurred next to Supermodel. With the
  exponent less 128, Spike's pixels match Supermodel's to 0.25 of 255 on
  average (2.5 before). A bug, so no switch for the old way.

Left as they are: Supermodel stores a polygon's transparency as a byte
(`t * 255 / 32`, so `t = 1` falls under its 1/32 cut-off); we keep
`t / 32`, as nothing says the hardware rounds that way. Supermodel wraps
texel addresses within each mip level's part of a page, we within the
whole texture sheet (a difference only for textures at a page's edge).
Supermodel draws a model's polygons grouped by their attributes, for
OpenGL; we draw them in memory order. Where a pixel centre lies exactly on
an edge shared by two polygons, the software renderer draws both and the
GPU (as OpenGL in Supermodel) one.

The GPU renderer keeps memory order too, as it must to draw the same: an
opaque polygon wins against one already there at the same depth, so the
order settles ties. With quads drawn whole, triangles, quads and bounded
quads alternated in that order, each change of kind a draw of its own (586
draws a gameplay frame, the GPU's time mostly theirs); the triangles now
go through the bounded quads' shader, their depth unchanged (28 draws, the
GPU a third quicker, every `gamerun --gpu-scale` hash the same). Drawing
each viewport's polygons kind by kind instead (`SPIKEOUT_BATCH_KINDS=1`,
kept as an experiment) was a little quicker still but changed a tied pixel
in 7 of 1218 frames (attract mode, render scale 3, quads); the owner chose
memory order. The window also leaves out the 3D when the layers above it
cover the whole picture (the stage the game draws behind its logo, the
heaviest frames): nothing of it shows.

Still different: Supermodel's lighting is its own estimate of the
hardware (per-pixel; the real chips may light per vertex); the Step 1.5
luminous rules; microtextures; translucency patterns; the polygon RAM's
"layered" polygons; line-of-sight reads. `gamerun --probe X,Y@FRAME`
lists every triangle at one pixel and what became of it, for comparing.

Timing: writes to high culling RAM and polygon RAM after the ping-pong
flip go into the update buffers in low culling RAM and are applied at
VBlank, after the frame is drawn, as Supermodel does (`m3::Real3d`).
Frame signals, as current Supermodel has them: the command port (the CPU
wrote the frame) and a write to tile generator register `0x0C` (it draws a
frame). When both come before the flip, or at VBlank for the ones after,
the frame takes block culling from the Mercury ASIC's mode word (bit 2,
set through JTAG), which replaces the 3D with white, as Supermodel draws it.
Both emulators, and we, still draw every frame. Spikeout sets block culling
three times in the attract mode and the start of a game (boot, the "TEAM
SPIKEOUT PRESENTS" title, the load before the stage), each time under a
full-screen 2D layer, so it doesn't show. The Mars mode word never sets
bit `0x40000`, so the sun stays clamped at 0 (Supermodel's sun clamp), as
our lighting always has it. `gamerun` prints the five mode words.

Widescreen (Display, Picture shape; the arcade's 496 x 384 by default, which
draws exactly as before: the GPU hashes are unchanged). As Supermodel's
widescreen and vf3-recomp's: viewports that fill the screen (x 0, y 0, at
least 495 x 383) get their frustum's left and right, and the side culling
planes, opened out by the extra width, and are drawn that much wider each
side (`m3::Real3dScene::set_extend`); smaller viewports stay where they
are. The 2D stays a 4:3 picture in the middle, and its layers are made as
wide (`m3::WideLayer`, after vf3-recomp's sides: no new art). Beside the
arcade's screen each side pixel is, in order:

- **Drawn by the tile generator from the name tables** (they wrap at 512;
  `m3::TilegenRenderer::set_extend`), on lines where a layer is scrolling:
  scrolled by 8 to 504 pixels (the map screen's faces panning), or apart
  from most of its lines (the character select's marquee, a loop of 62
  tiles and 2 blank), or, without line scroll, whose scroll register
  changed in the last 2 seconds, or whose map row is a panorama one screen
  wide. The stages' skies (layer 3, scrolled 0-7 as the camera turns while
  the game rewrites the tiles) are 496 pixels round: each map row a run of
  62 tiles written round the map's 64, its last two columns the first two
  again (after vf3-recomp's runs of tiles). Wrapped at the hardware's 512
  they showed a 16-pixel jump beside the screen; they're drawn wrapping
  every 496, always (else a still camera fell back to edge colours, which
  didn't match the clouds). And on each side of a picture, where the tile
  at the screen's edge is the row's background (at least 4 of the screen's
  62 columns: plain bands, the orange round the title's logo and its band;
  the orange is dithered, two shades a pixel apart, which an edge colour
  would average), that tile is carried on exactly (a photo's tiles are each
  different, so the map screen's faces aren't). Layers that never scroll
  are otherwise pictures the
  size of the screen (the title, the character select: past the screen
  their name tables hold nothing, or the other side).
- **The row's last 8 pixels repeated**, where its 16 pixels at the edge are
  opaque and within two steps of the 5-bit colours, and so are the rows
  above and below: plain bands keep their dither or grain as drawn (the
  character select's silver bars change along the row tile by tile, so no
  one tile carries them on; their average made the sides flat).
- **The row's last P pixels repeated**, where the 192 at the edge repeat
  every P (32-160) pixels to within 24 levels on average: the red wall
  behind the title's transition is a 496-pixel photo of riveted panels
  (62 different tiles a row), repeating about every 84. P is chosen for a
  band of such rows together, so that they stay aligned.
- For a row between those (a border, a line of the logo): the nearest
  one's within 8 rows; above the 3D, however far, so that what the arcade's
  2D covered stays covered.

Edge colours and repeats are carried only on a side where most rows (60%)
have one, so a picture whose edge is plain here and there leaves no
streaks. The sides show the 3D only where it reaches the arcade screen's
edge on that side somewhere (`src/gpu/shaders/screen.frag`): on the 2D
screens the 3D is in the middle, and what it has past the arcade's screen
(a white streak waiting beside the title) the arcade never showed.
`gamerun --wide 93` writes widescreen screenshots as the window draws them
(16:9), and `--dump-layers` each tile layer's whole name table.

Widescreen HUD (Display page, an enhancement: off by default; issue 44's
suggestion, the owner's choice 2026-12-06): with a wider picture shape, the
game's HUD moved out by the sides' width, 21:9's too (the owner first
chose 16:9's 93 pixels at most, then the whole width). Moved: the face, name,
score and energy bar, SUPER ATTACK, the enemy's panel, the credits, a hit's
points and combo, the K.O. count, the other players' panels and the radar
(a 3D viewport of its own, 0x800000 at priority 3: its picture moved right,
the G and S marks with it. Zoomed in its yellow frame (Start in play) it is
a box of its own, not the whole screen: the box is moved, since moving only
its picture cut the map off at the box's old place (issue 49, 2026-12-08;
the plain radar's pictures the same, byte for byte); off play, the bottom line's CREDIT(S) and the
copyright line ((C)SEGA, the years and the SEGA logo; the owner's request).
Each row's pieces move whole to the side their middle is on (the copyright
starts just left of the screen's middle); one about the middle stays
(PRESS START BUTTON, drawn by the credits' routine too). A piece is one HUD
part's cells (2026-12-07): the middle slot's text under TIME (CHARGE, and
HIT!! after a big hit, normal or wide: 0x104080 bit 0x4000) shares its rows
with the hit's CHARGED ATTACK x 2 on the right, and joined to it they went
right together (seen in the bot's stage 1, CHARGE at 3948-3949, and HIT!!
from a state); the copyright line's three draws count as one part. Proved:
the 2D and the moved HUD hashed every frame, before and after, over ~4,000
frames of stage 1 and the HIT!! test: only those frames differ (unit test
"tile sides: a HUD piece is one part's cells"). A part's
pieces one on another are one stack and go where its widest row does
(2026-12-12, the owner's find): the charge count is a row higher than the
CHARGE beside it, and that row alone, right of the middle, went to the
right (unit test "tile sides: a HUD part's stacked pieces go together";
network protocol 17, as the marks are in a joiner's state). What the HUD
covered is put back where it was (the title's yellow), not left a hole.
Which cells are the HUD's is kept in save states (state format 6,
network protocol 13; older states load without it: a part drawn once, the
copyright line, stays put until the game draws it again). The marks are
made the same with the option on or off (the save files are equal), and a
state loaded with it on gives every picture as the run that never stopped. Left in the middle: TIME, its digits and rope
gauge, and every message (START!!, BREAK THE GATE!!, the bonus tally,
BONUS GAME!), which share the HUD's layer and tiles. Which cells are the
HUD's is told by who drew them (`games/spikeofe_hooks.cpp`: the game's HUD
routines, by the return addresses their calls wait for, and what each wrote
straight into the layer's buffer); the tile generator draws those cells
again moved (`TilegenRenderer::hud`), the arcade's picture as it was. The
game's own state is untouched (observers only; network play unchanged):
proved by hashes against main (every 3D and 2D frame and save states, off;
the game state and 2D layers, on). Turned on or off, or the picture shape
changed, with the menu open: drawn again at once. `gamerun --wide 93 --wide-hud 93` shows it (21:9:
`--wide 207 --wide-hud 207`).

The title's doors (between the character select and the map) and its
strips (after the attract sequence) are parts of one tile map (0x53, the
whole title, 62 x 48), drawn by the game each frame at the screen's edge,
wider or narrower as they slide; the rest of each door is never written, so
the name table holds nothing past the screen. Their sides come from that
map instead (`m3::TileSides`): observers in the recompiled code
(`m3::GameSpec::hooks`, `games/spikeofe_hooks.cpp`; the lifter emits a call
at those blocks) watch the routine that draws tile maps (0x948c), the fill
(0x7e34) and the copy to the name tables (0x8200), and keep what a map would
have put past the screen's edges, 26 columns each side (21:9's 207
pixels; 12, 16:9's, until 2026-11-04: at 21:9 the title, its doors, the
intro's "TEAM SPIKEOUT PRESENTS" and the linking screen's right side ran out
of them 96 pixels out, the 3D showing past that), entries remapped as
the game does, shown when the game copies that layer. Past the map's own
edge a row's edge tile is carried on where it is the row's background (the
band, as when the title is still). The title's riveted wall is a photo of
62 different tiles a row (no tile repeats, and the photo doesn't wrap: its
ends differ by 22 levels where neighbouring columns differ by 14); past the
map's edge it is the title itself again 31 columns along (a door's width,
half the title): the rivets, about 50 pixels apart, stay 49 and 48 apart
across the joins, the smoothest joins of the spacings that keep them. So
the wall slides with the doors and the leaving bands stay widened; the
still title's wall sides change from the guessed repeat to these. A map
drawn again clears only the rows it covers (the band is redrawn while the
wall stays), and a fill may start a row above the layer (the last band's
clear). `WideLayer` makes every side as before and then puts the
kept rows' sides over it, so nothing else changes: the 4:3 picture and
every other 16:9 picture from power-on through the attract sequence are the
same (597 of 597, and every frame of the strips but their own), and the
hooks only read the game's state (save states and replays unchanged).

The tile generator draws the other layers' sides in that pass too, in
front or behind as on the screen, so a marquee in front of such a picture
stays in front (the linking screen's "PLEASE WAIT ... LINKING NOW" runs
the full width, as the character select's does); and a row counts as
having the game's own columns only where a map put a tile there, the rest
left to the usual sides (they had shown through as white stripes).

The linking screen (a player joining a game in progress: "THE NEW TEAM",
one picture for each fighter, maps 0x39-0x3c) is a spotlight on white,
near black at its left edge, with nothing past it in the map. Past that
edge the fade goes on (`TileSides::kFade`, `WideLayer::fade`): each row
starts at the rate the picture darkens over the 12 pixels in from the
edge (averaged over 4 pixels at each end and over the rows within 12,
the nearer weighted more, those not grey or crossed by something in front
past the edge, such as the marquee, left out) and eases into black
1.5 times as far out as that rate would reach it, so the spotlight closes
in its own curve, smoothly; the layers in front are drawn over it. Its right edge is white and carried as before.
Checked against the build before: the title's doors (601 pictures), the
attract sequence from power-on (1245) and a two-board join (357, both
boards: select, map, game select, play) are the same but the linking
screen's frames.

After a game over (the owner's report, from a network game, 2026-10-28;
offline the same): the ranking (TOP SPIKERS, map 0x81 on layer 2, 62 x 48)
comes in behind gates and goes out through the title's doors; then the
game clears the layer with a routine of its own (0x795c, the whole layer
blank), which the hooks didn't see, so the title's kept columns stayed
past the edges of every screen after it (the red wall and band beside the
attract sequence's demos). The clear is hooked now: the layer's kept
columns go with it (`TileSides::clear_layer`). The ranking itself is a
red spotlight near black at both edges; its rows' edge tiles carried on
had made the sides bright red, so it fades on past both edges as the
linking screen's does, each row from its own edge (its pixels taken as
the picture's own by their colour, red, where the linking screen's are
grey). Checked on a game played to its end (every 100 frames to 13,500):
the clear changes the 16:9 pictures from the ranking on only, the fade the
ranking's only, the 4:3 pictures none; the linking screen's pictures the
same as before, both cabinets'.

### Checked: the parked van's wheels change texture (owner, 2026-11-21)

Stage 1: after the dock gate is broken, on the stairs looking back at the
car park, the parked truck's wheels change their texture as the camera
moves (a striped gold look, or dark tyres). Seen with smooth motion off
too. **Supermodel shows the same: the game's own look, left as it is.**
Compared with the 3D frame dumps (docs/frame-dump.md), both ways:
- Our scene in Supermodel: the owner's state at frame 18328, dumped every
  3 frames over 18330-18420 (31 dumps) as the camera turns, drawn at 4x by
  our GPU renderer and by Supermodel 77d28ee: the same models (568), and
  in the truck's area under 0.01% of the pixels differ by more than 24
  (edges only); the wheels change alike in both.
- Supermodel's own scene: the owner played to the same place in the
  patched Supermodel (SUPERMODEL_DUMP_3D=1, three Alt+S dumps): its own
  game shows the striped wheel in two shots and dark tyres in the third,
  as ours does; each dump drawn by both renderers alike (the same 471,
  462, 464 models).
Only a real Model 3 could still differ, where the two emulators agree.
The dumps hold the ROM's models and textures: kept outside the repository
(Z:\Emu\tmp\van), never committed.

### Quads drawn whole: their corners once a quad (2026-11-28)

The owner's window dropped to 60-90 pictures a second on stage 1's way out
of Spiker's camp (render scale 4, smooth motion, quads on), every other
place fine; the game itself at 57.52 throughout, the GPU 91% busy. Off,
quads: 36% and 100 a second. The view (the owner's F9 at 6119) has ~4,000
quads drawn whole (the coast road ~1,800); each pixel of each re-read the
quad (192 bytes) and re-projected its four corners to the screen, the same
for every pixel of it: gamerun --gpu-time 4 --wide 93 --quads, 10.2 ms of
the GPU a frame, 3.2 with that arithmetic left out, 3.0 with quads off.
Now scene.vert works out the corners on the screen and their 1 / distance
once a vertex (flat outputs) and scene.frag only does what depends on the
pixel: 4.1 ms; the window 45% busy at a steady 100. The same arithmetic in
the same order: the GPU pictures hash the same as before (stage 1's way
out, the coast road, the shipyard, the reception hall; 60 frames each, at
render scale 1 and 4). The window's GPU drawing only: nothing in the game
or the network changes. (SPIKEOUT_BATCH_KINDS, triangles with their own
pipeline: 9.0 ms then, not the cause.)

## Sound board

`m3::SoundBoard` and `m3::Scsp` are adapted from Supermodel's SCSP (ElSemi's,
through MAME's conversion). Changes made on the evidence of the board or
the chip's documented register layout:

- **Supermodel's newer SCSP brought over (2026-12-14):** its commit
  b1f2c16 (2026-10-21), which follows Mednafen's, tested on hardware. The
  effect DSP: a memory access is done during the step after the one that
  asks for it, a word read is there 2-3 steps later, its registers keep
  their values from sample to sample, NOFL is bit 8 of a step's last word
  (we read bit 15). The voices: envelopes clocked at the chip's own rates
  (the attack exponential from -60 dB, where ours used tables of times), one
  LFO a slot for pitch and level, running whether the slot plays or not,
  the chip's 17-bit noise generator, pitch with 14 bits of fraction, FM
  heard five slots later. The timers: a written count is loaded at the next
  clock, the count wraps and goes on (before, it stayed at `0xFF`, pending
  again until reloaded: MAME's note from Sakura Taisen on a Saturn).
  Checked against Supermodel's own code run beside ours, its RAM cut to our
  512 KB: 1,500 random set-ups (9 million samples of both chips) and 205 s
  of the game's own sound program, every sample, timer and slot monitor
  the same. In play it is hard to hear: a bot's fight has the same loudness
  and the same peaks of autocorrelation. It costs about a fifth more time
  (1.4 ms a frame against 1.2, the least of six runs each on a busy PC).
  The old code isn't kept behind a switch. Old states load, converted: the
  sounds playing go on at their level, the LFOs start anew.
- **Done:** 512 KB of RAM per SCSP (MAME's map of the board; Supermodel
  has 1 MB). Reading the MIDI status byte doesn't take a byte from the
  FIFO, and its empty/full flags read correctly (Supermodel has both
  since b1f2c16).
- **Done: MIDI timing:** each byte reaches the SCSP's FIFO when its stop bit
  has gone out on the main board's serial line, 320 µs apart (`gamerun`
  runs the sound board a frame behind the main board, each byte at the
  same point of its frame; the window keeps their spacing on the audio
  device's clock). Supermodel passes a frame's bytes at the start of the
  sound board's frame. One byte at a time showed two bugs in the SCSP
  taken from Supermodel, both fixed as MAME has it: the MIDI interrupt
  stayed pending only until its level was next worked out, not while the
  FIFO holds a byte; and the register read gave the FIFO's flags after
  taking the byte, so the last byte read as "empty". The 68000's interrupt
  line is also updated as soon as it touches the interrupt registers or the
  FIFO, not only at the next sample, so a handler that returns quickly
  isn't taken a second time (that read an empty FIFO as a byte).
- **Sync:** in the window the sound board runs on the audio device's
  clock, as the real one runs on its own crystal, and takes each frame's
  MIDI bytes when the main board finishes the frame: a command plays up to
  a frame (plus the device's buffer) late, and a slow main-board frame
  delays commands instead of making the sound crackle. `gamerun` runs it a
  frame at a time after each main-board frame (as Supermodel does), so runs
  repeat exactly.
- **Checked against Sega's SCSP user's manual** (1997): timers count up
  every 1-128 samples and interrupt at the overflow, `256 - TIM` counts
  (5.805 ms from `00` at one a sample); timers B and C, MIDI out and the
  per-sample interrupt share the level in bit 7 of SCILV0-2 (Supermodel's
  "B and C share B's level"); MIDI input is pending until the FIFO is
  empty; KRS `0xF` turns key-rate scaling off; LPSLNK holds the envelope at
  its peak until the loop start. Fixed from it: SCIPD takes only bit 5 (the
  CPU interrupt) from a write, where the whole word was stored; the level
  comes from every pending, enabled source (bits 0-10, MIDI out empty and
  each sample now pending too), not just MIDI and timers; LPSLNK reaching
  the loop start under the decay level stays in decay 1 (Fig. 4.11).
  Spikeout enables only MIDI in (level 3) and timers A (2) and B (1), so
  its sound is unchanged.
- **Also fixed from the manual:** a rate of 0 is no change whatever the
  key-rate scale ("when AR = 00H the amount of change is 0"); Supermodel and
  MAME added the scale to it. SSCTL 1 now plays noise and 2 silence through
  the slot's usual envelope and levels (Supermodel played nothing and left
  the slot's envelope stopped, so it never ended). Spikeout keys no noise
  slots, and its rate-0 stages already came out at 0, so its sound
  is the same.
- **Fixed (issue 5, 2026-12-14): hits sounding twice.** The effect DSP's
  delay table, MADRS, is 32 words at 0x780-0x7BF (the manual's Fig. 4.5,
  as Supermodel cites it, without a mirror since b1f2c16); we had it
  mirrored at 0x7C0-0x7FF, as MAME and the older Supermodel do. The sound
  program loads the table as it starts and clears 0x7C0-0x7FF after it,
  which wiped one entry on SCSP 1 (0x33C0) and three on SCSP 2 (0x52C0,
  0x33C0, 0x43DC): an attack's sound came again 370.4 and 380.4 ms later
  (the table's 0x3FCF and 0x4188 samples, from 0 instead of 0x33C0), not
  70 and 80 ms. Measured (autocorrelation) in the reporter's video of our
  build, not in its Supermodel part, and in a bot's fight here: gone with
  the fix. A state saved before it keeps the wiped table, and the echo.
- **Outputs:** the board has two stereo outputs, SCSP 1 at the front (CN8,
  with the music) and SCSP 2 at the rear (CN7), from Supermodel's notes on
  the cabinet diagrams of other Model 3 games; Spikeout's own wiring isn't
  known. `SoundBoard::render` gives the four channels, or their average
  as stereo (Supermodel's downmix), which is what plays for now.

## Music board (DSB2)

`m3::Dsb2`: the board's own 68000 runs its program; the decoder is a
black box modelled by its commands (Supermodel's decoding) and minimp3.

- **Done (board):** commands come over the 31,250-baud serial line, one
  byte every 320 µs, each raising IRQ 1 until the 68000 reads it from the
  8251 (MAME's map of the board); Supermodel hands the board a frame's
  bytes in a burst, 500 cycles apart, and its status register always says
  a byte is there.
- **Clock:** 11 MHz, from the board's 33 MHz crystal / 3 (MAME's board
  notes; Supermodel uses 11 MHz too, MAME's device 8 MHz "unknown").
- **Kept from Supermodel, unverified:** IRQ 2 as a 1 kHz timer; the
  meaning of the decoder's volume and stereo commands (`0xB0`/`0xA1` and
  others: which speaker each sets is marked "?" there); a start address
  sent while a track plays makes the loop; decoder status always 1.
- **Mixing (Supermodel's):** the music is added to SCSP 1's output, the
  front pair, at the decoder's volume. We first routed it through the
  SCSPs' external inputs (MAME's note that it "should be chained with SCSP
  EXTS"), but Spikeout never sets the effect levels of slots 16/17 that
  carry those inputs: the "levels" seen there were sound effects playing on
  voices 16/17, so the music came and went with them. The game starts the
  attract mode's first track at 12.1 s, as "TEAM SPIKEOUT PRESENTS" fades
  out (a real board's recording agrees), with every decoder volume at 0,
  and sets them to `0x5A` in the same burst of commands.
- **Balance:** unknown on a real cabinet (each board has its own output to
  the amplifiers). Supermodel takes the SCSP's 18-bit output (DAC18B, which
  Spikeout sets) unscaled, four times MAME's level, so its sound effects
  sit 12 dB higher against the music than MAME's; we follow Supermodel.
  `--sound-volume` / `--music-volume` set them apart.
- Linear interpolation from 32 to 44.1 kHz.

## Settings EEPROM and security board

- **Done (datasheet):** the 93C46's dummy 0 bit before READ data. Supermodel
  leaves it out (its notes say shifting in an extra bit "causes problems");
  we show it on DO after the last address bit, and D15 comes with the next
  clock, as the datasheet has it. A write refused because writes are
  disabled starts no programming cycle.
- **EEPROM programming time** (improved): busy in real time on the CPU's
  clock, 1.75 ms a word, 1 ms an erase, 8 ms for all words (MAME's generic
  93Cxx times; Supermodel: 5 DO reads, microseconds). The board's part is a
  "93C46A" (MAME's board notes) of unknown make, and makers' datasheets
  give 2-10 ms, so the exact time is still a guess; milliseconds isn't.
  Writing a blank EEPROM's defaults now takes the game about 0.1 s more.
- **Kept between runs** (2026-10-21; as a cabinet, and Supermodel's NVRAM
  folder): the window saves each board's EEPROM and backup RAM and gives
  them back at the next start, so the operator's settings and the rankings
  stay (before, every run was a new board). Test runs (`--frames`) and
  `gamerun` still start blank, so they stay repeatable. The settings' layout
  and checksum (CRC-16-CCITT of words 6-34 in word 3) were found through the
  test menu (`tools/arcade_settings.hpp`); the window's Arcade settings page
  writes them as the test menu does (both copies, the checksum, then a
  restart; it leaves the count of saves, word 6, as it is), and the game
  keeps them, as checked by reading them back after it starts.
- **Free play** (2026-10-21): the operator's own COIN ASSIGNMENTS setting
  #27, the low byte of EEPROM word 11 (found by writing values there and
  reading the test menu: 1-26 coins and credits, 27 FREE PLAY on both
  chutes). The menu's Free play sets 27, or back to 1 (the game's default, a
  coin a credit): the attract mode then shows PRESS START BUTTON and FREE
  PLAY, and Start starts with no credit, as on a cabinet set that way.
- **Region** (2026-10-21): the country is the high byte of EEPROM word 12
  (in RAM at `0x100198`), 1 Japan, 2 U.S.A., 3 export, 4 Australia. The
  operator's test menu shows it but skips it; the game's own code has a
  hidden COUNTRY SETTING page that steps it 1-4 (it skips 0 INTERNATIONAL and
  5 KOREA, whose names it also holds), and MAME's notes give the region of
  other Model 3 sets as fixed by their ROMs. This set writes 3 (export) into
  a blank EEPROM. The menu's Region writes the byte as that page would: the
  game then boots as that country (Japan shows its warning screen first; the
  test menu shows JAPAN, U.S.A., EXPORT or AUSTRALIA) and keeps backup RAM
  from another. A real board set this way would behave the same, but no
  board of another region of this set is known to compare with.
- **Security board status** always reads 0 (never busy) and the first data
  read after a restart gives `0xFFFF` (Supermodel); the game polls the
  busy bit, so a real board takes time per word. Needs a real board.
- **315-5881 stream on malformed data**: where MAME's code reads or writes
  outside its buffers (a compressed line whose last run goes past the end,
  a -1 shift at the start of a line, a plain substream after a compressed
  one), ours stays in bounds; on valid data the output is the same
  (checked against Supermodel's copy of MAME's code on 3,000 random
  streams). Some s-box entries are unknown in MAME too (255).

## Network board

- **Done:** `m3::CommBoard` runs the board's own 68000 (Moira) on the
  firmware the game uploads; it is what `gamerun` uses. The behavioral
  simulation (`m3::SimNetBoard`, Supermodel's `SimNetBoard`, which fakes the
  firmware's results) stays available with `--netboard sim`.
- Evidence from the firmware so far: as master on a ring of one it reports
  status 1 = `0x2021` (one machine, index 0), the same value Supermodel's
  simulation hard-codes; as a slave it waits for a master's frame and, after
  about 0.55 s, reports "no carrier" (status 1 bit 11), which the game shows
  as NO CARRIER! CHECK NETWORK CABLE. That is the correct behavior for a lone
  slave, so a lone cabinet needs its link setting to say master.
- How a lone cabinet's link behaves (Supermodel requires a TCP loopback).

### Real board: what is known (in progress)

Board 837-11861 (MAME `m3comm.cpp`): 68000FN12, 40 MHz crystal, 315-5804,
two 315-5917 link chips, Lattice 315-5958 host interface, 64 KB 68000 RAM,
128 KB comm RAM in two banks. MAME and Supermodel's `CNetBoard` agree on
the 68000 map: `0x00000` RAM (the PowerPC's net RAM at `0xC0020000`, one
byte-swapped 68000 word per PowerPC word: this is where the game uploads
the firmware), `0x40000` control (`0x00` comm bank, `0x40` IRQ 5 ack,
`0xA0` IRQ 2 ack, `0x80` LEDs, `0xC0` node ID?, `0xE0` ?), `0x80000` comm
RAM, `0xC0000` I/O registers shared with the PowerPC at `0xC0010000`
(`0x88`/`0x8A` status mailbox, `0xC0` holds the 68000 in reset while 0;
link chip: `0x10` rx status, `0x14`/`0x16` rx enable / IRQ 6, `0x18` tx
status, `0x1A`/`0x1C` tx enable / IRQ 4, `0x40`-`0x46` rx/tx offset and
size shifted in a byte at a time).

Unknown in both (they guess): 68000 clock (MAME "10 MHz random",
Supermodel 4 MHz), IRQ 5 source (MAME a 100 Hz timer, Supermodel 4 per
frame), IRQ 2 (MAME: host write to `0x88`), link status values (both
return 5), I/O register 0 (MAME returns 1; Supermodel sets bit 0 on IRQ 2
ack). They **disagree** on comm RAM byte order seen by the PowerPC
(Supermodel: byte `n` ↔ 68000 byte `n ^ 3`; MAME: `n ^ 2`) and on banks
(MAME: both CPUs see the bank the 68000 selects).

Our choices (`m3::CommBoardOptions`), still to confirm from the firmware
or a real board: 68000 at 10 MHz; IRQ 5 once per main-board frame (see
below; MAME's free-running 100 Hz stays as `irq5_per_frame = 0`); link
status registers read 5; comm RAM byte order Supermodel's
(`^3`); both CPUs see the selected bank; I/O register 0 bit 0 set by the
IRQ 2 ack (the game waits for it after each command, so it has to come
from somewhere). The link chip: writing `0x80` to `0x1A` sends
`[tx offset, tx size)`, `0x8C` to `0x1C` holds IRQ 4 (transmit complete);
`0x80` to `0x14` and `0x8C` to `0x16` take the next frame into
`[rx offset, ...)` and raise IRQ 6. The firmware's handlers (IRQ 2 at
`0x22AA`, 4 at `0x2260`, 5 at `0x2056`, 6 at `0x20C0`) read `0x82`/`0x83`
(interrupt status) and `0x10`/`0x11`, `0x18`/`0x19` (link status) and
branch on bits of them: those branches are where to look for what the
real chips report.

What the firmware's handlers settle (`hardware-notes.md` has the detail):

- **IRQ 2** is a command from the main board: at boot the handler reads
  status 0 and takes the command from it, so it follows the host's write
  to status 0 (`0x88`), as MAME and we have it.
- **IRQ 5** is a tick (flag, counter, LEDs; in link mode it also swaps the
  comm RAM bank and posts its counter at comm RAM offset 6). It has to be
  locked to the video frame: the game checks lock-step every frame
  (`0x7425C`: each cabinet's frame counter, offset 476 of its node, must
  be the game's own minus 1, or "Communication error !! (Sync_sys_broken)"),
  and with MAME's free-running 100 Hz a lone master shows that error in the
  attract mode within 30 s, while with IRQ 5 once per frame (or four times,
  Supermodel's number) it plays on (5,125 frames, into a stage). We raise
  it at the end of each main-board frame (`CommBoardOptions::irq5_per_frame`,
  1). What drives it on a real board (a video sync line?) isn't known.
- **Link status 5** has none of the bits the handlers treat as errors
  (receive `0xB8`, transmit `0x02`, interrupt status `0xA0`), and the
  firmware itself writes 5 to the transmit status and to `0x81`, so 5
  reads as "fine": consistent, though the other bits' meanings are still
  unknown.
- **Comm RAM byte order:** the game reads and writes comm RAM only with
  byte-reversed 32-bit accesses (`lwbrx`/`stwbrx`), and the firmware copies
  32-bit values the game gave it (`$500`, `$504`) into each frame header
  with `move.l`. For those to arrive as the same value the board must
  reverse all four bytes: Supermodel's `n ^ 3`, which we use. MAME's
  `n ^ 2` would swap their halves. **Confirmed running the link:** the
  game reads the firmware's tick counter with `lhz` from `0xC0000004`
  (`0x6FD3C`), a big-endian halfword load, and the firmware stores it
  byte-swapped (`rol #8`) at 68000 offset 6. With `n ^ 3` the game gets the
  counter (`0x022A`, `0x022C`, ...); with `n ^ 2` it would get it
  byte-swapped, and the firmware's `rol #8` would have no reason to be there.
- **Banks: settled by linked boards.** In link mode IRQ 2 and IRQ 5 swap
  the bank, and the frame header is written once in each bank. A ring of
  one runs the same either way, but with two boards (`gamerun --boards 2`)
  only one choice works: when the main board sees the bank the 68000
  selects (MAME), both cabinets leave NETWORK CHECKING and play together;
  when it sees the other one (`--net-other-bank`), the link runs (status 1
  `0x2041`/`0x2042`, frames every tick) but neither game ever leaves
  NETWORK CHECKING (5,188 frames).
- **A slave's tick (IRQ 5) comes from control register `0xE0`.** The
  slave's IRQ 5 handler (`0x2056`) clears D4 without saving it, and D4
  counts the polls since the slave armed its receiver: when the master's
  frame comes in, D4 must be under 2 (`0xAE0`), or the slave answers
  `$6502` instead of `$68xx` and the master never gets past its first
  command. So the tick has to come right with the master's frame, not from
  the slave's own (unsynchronized) video frame. The slave's IRQ 6 handler
  (`0x20C0`) writes `0xE0` exactly when it is in the phase that needs a tick
  (`$60E` = 2), and nothing else writes it; we raise IRQ 5 on that write
  (`CommBoardOptions::irq5_on_e0`; `gamerun --net-e0-irq5 off` turns it
  off). The master never writes `0xE0`; its tick stays once a main-board
  frame. MAME's TODO calls IRQ 5 the "data frame exchange cycle start
  signal on MASTER", source unknown.
- **Transmit complete waits for the frame being received.** In the data
  phase each side sends with its receiver armed, waits for transmit
  complete (IRQ 4), then looks for the other side's frame and gives up if
  its tick flag (`$608`, never cleared in the slave's data loop) is set
  (`0xC94`, `0xEF4`). The slave sends its 12,800-byte frame as soon as it
  has answered the master's small one, the master only after that answer
  reaches it, so with IRQ 4 after each frame's own time on the wire the
  slave always gives up (status 1 bit `0x40`) in the first exchange. With
  IRQ 4 held until the armed receiver has its frame too, as on a ring whose
  transmitters are clocked by what they receive, rings of 2, 3 and 4 run
  (`CommBoardOptions::send_waits_for_receive`; `--net-send-waits off`
  restores the other). The wire time itself is a guess, 4 MB/s
  (`link_cycles_per_byte`, `--link-byte-cycles`).
- **Linked play:** with board 0 set to master and the others to slave
  (setting 2), rings of 2, 3 and 4 come up (status 1 `0x2021 + 0x20 *
  (n - 1) + index`, index from 1), stay up through attract mode and
  play, and a 2-player game shows each cabinet the other's player.
  Registers seen but not understood: control `0xC0` (`0x7FFF` with each
  small frame, a per-node table value with the data frame: a timer?).
- **Linked games ran in slow motion: the tick and the wire (2026-10-26).**
  The owner saw a network game lag (slow motion, late controls, a jerky
  picture) at a steady 57.5 frames a second. Measured: the game's logic
  counter (`0x1000A8`, raised each pass of the main loop at `0x6D78C`)
  went up 399 in 599 frames on two linked boards, 600 in 600 alone or as
  a lone master: every third frame `0x6DBE0` found another cabinet's frame
  counter (its node, `+28`) two behind its own and the loop put its
  counter back and skipped the frame. Three linked boards ran at 1/2,
  four at 2/5 (with IRQ 5 once a frame, the wire at 4 MB/s). Neither the
  link's delay, the turns nor the wire alone changed it; IRQ 5 did, the
  master's and the slave's apart (a slave's other tick being `0xE0`'s):

  | master / slave ticks a frame, wire | 2 boards | 3 | 4 |
  |---|---|---|---|
  | 1 / 1, 4 MB/s (before) | 399 / 599 | 299 | 239 |
  | 4 / 1, 4 MB/s | 599 | checking | checking |
  | 3 / 1, 20 MB/s (tried, withdrawn below) | 599 | 599 | 599 |
  | 3 / 1, instant | 599 | 599 | 599 |

  **Withdrawn (2026-10-26): that table was wrong.** The logic counter
  goes up even when the game isn't running properly: with 3 ticks a frame
  every board sat on a black (or red) screen with only INSERT COIN, no
  attract scenes, while the counter said full speed. The defaults went
  back to 1 tick a frame (slaves as the master) and 2.5 cycles a byte.
  Measure speed from pictures instead: `gamerun --renderer gpu
  --gpu-scale 1 --gpu-hash-frames --screenshot X.png` prints each board's
  3D picture hash every frame; in a moving attract scene a game at full
  speed makes a new picture every frame. Frames 1500-2099, new pictures
  of 600 a board:

  | setting | 1 board | 2 | 3 | 4 |
  |---|---|---|---|---|
  | 1 tick, 4 MB/s (default) | 600 | 400 | 300 | |
  | 1 tick, 20 MB/s or instant wire | | | 300 | |
  | 2 ticks or 4 ticks | | | stuck on COMMUNICATION BOARD DOWNLOADED | |
  | 3 ticks | | | 600, but a blank 3D scene | |
  | first tick 0.25 / 0.75 of a frame late (`--net-irq5-phase`) | | 400 | 300 | |
  | first tick 0.5 of a frame late | | 240-300 | 200-240 | |
  | slaves no own tick, only `0xE0`'s | | 300 | 200 | 0 |
  | `--net-other-bank` | | 0 | 0 | |

  Why it skips: `0x6DBE0` allows each cabinet's logic counter as received
  (node `+28`) to be at most 2 behind its own (`0x140028` is 0, so own-2;
  1 would mean own-1); `0x6D7EC` takes the counter back when not. The
  partner's counter arrives 3 frames old on 2 boards, 4 on 3, 5 on 4: a
  frame more for each cabinet in the ring. The node each board checks is
  its own data come back round the ring (mask `0x14002C`: the master's
  `0x80000001`, a slave's `0x40000001`); node structs at `0x140400` and
  `0x140700`, `+28` the logic counter, `+0x58` the frame counter.

  The timeline (`gamerun --net-trace N --net-host-trace FRAME:N`: the
  68000's register accesses and the main board's comm RAM bursts, by 68000
  cycle), 2 boards, in frames:
  - master: bank swap at 0.001 (IRQ 5); sync out (7 bytes from `0x80`,
    in at `0x90`) 0.005; sync back 0.140; data out 0.146 (`0x3200` bytes
    from `0x100`, in at `0xD00`); the slave's data in 0.33.
  - slave: own tick, bank swap 0.001; sync in 0.114, `0xE0`, bank swap
    back 0.117; sync on 0.118; its data out 0.124 (before the master's
    has come); the master's data in 0.35.
  - each main board, once a frame at 0.675: reads `0xD00-0x15FF` and
    `0x1900-0x21FF` (the nodes), writes its own `0x100-0x9FF`.

  So each board sends its whole table and receives it a node's part
  (`0xC00`) on: the layout of a ring that shifts the data through every
  node in one pass (a slave's transmitter clocked by what it receives).
  Here a slave's frame went out whole before the master's arrived, carrying
  last frame's: a frame lost at each slave. `CommBoardOptions::
  ring_forwarding` (now on by default; `gamerun --net-ring-forwarding off`)
  holds a slave's frame whose receive area lies inside it until the next
  frame comes in, and sends it with that in place. With it the master
  runs at full speed on rings of 2, 3 and 4, all boards showing real
  attract scenes; the slaves at 2/3 (400 of 600) whatever the size.

  What's left is the master's bank: a slave swaps twice a frame (its own
  tick, then `0xE0`'s), so it sends from and receives into the bank its
  main board uses; the master swaps once, so what it receives (the
  slaves' data) goes out again only two frames on, and each slave's own
  data comes back 3 frames old. Tried with forwarding, none better
  (3 boards, new pictures of 600, master / slaves): first tick 0.6 of a
  frame late 450/400, 0.75 or 0.9 600/400; slaves without their own tick
  600/300; the main board on the other bank, slaves without their own
  tick 600/300 (without forwarding 200 all); master 2 ticks, slaves none
  219 all (4 boards: stuck); receiving into the other bank: stuck (the
  firmware reads what it receives, and that took the sync frames too).

  **The ring model (the default since 2026-10-26, the owner's decision;
  `--net-old-link` / `CommBoardOptions::use_old_link` for the link as it
  was): every board at full speed.** From the firmware (disassembled with
  `gamerun --net-disasm`): IRQ 5's handlers (master `0x208C`, slave
  `0x2056`) swap the bank when `$60F` is set (it is, once linked), IRQ 2's
  (`0x22AA`) always; the master's loop waits for IRQ 5 (`$608`) to start
  each exchange (MAME: "data frame exchange cycle start signal on
  MASTER"), and a slave's IRQ 5 comes from its own write to `0xE0` when
  the master's sync is in, the handler clearing its poll count (D4). So a
  slave's own end-of-frame tick (ours, `slave_irq5_per_frame` as the
  master's) isn't in the firmware's design. Working through the banks:
  data that passes through a node must go out from the bank it came into,
  and the main board must read what came in and write into what goes out
  next, with one swap an exchange. That's a double buffer: the main board,
  and the data frames coming in, on the bank the 68000 hasn't selected;
  the 68000's own sync frames on its own. Together:
  1. slaves pass the master's data frame on as it comes (`ring_forwarding`);
  2. the double buffer on every board (`double_buffer`);
  3. a slave's tick only from `0xE0` (`slave_irq5_per_frame` 0).

  New pictures of 600 (frames 1500-2099), every board:

  | | 2 boards | 3 | 4 |
  |---|---|---|---|
  | as before (`--net-old-link`) | 400 | 300 | |
  | all three (default) | 600 | 600 | 600 |
  | without forwarding | 600 | 400 | 300 |
  | double buffer on the master only, slaves' own tick kept | 600 | 600 | 600 |
  | with the slaves' own tick | | 0 (stuck) | |

  Run to frame 7200 (3 and 4 boards): linked all the way (2 packets a
  frame each way), every board on the same attract scene, and new pictures
  as a lone cabinet's over the same stretches (1690 of 1800 against 1691
  through the attract's still moments). The window showed the master at
  full speed too (the owner watched it; its log: logic +300 a 300 frames).
  Not settled: the real hardware's banks and IRQ 5 are still unknown;
  this is the arrangement the game's own lock-step check accepts at the
  arcade's speed. Made the default (2026-10-26), proved: a lone cabinet's
  pictures as before, hash for hash (2400 frames; its network board is
  held in reset, so none of this touches it); `--net-old-link` as the old
  default, hash for hash (3 boards, 2400 frames); network play (two
  gamerun processes, 2 cabinets, 1500 frames) every picture of both
  boards the same as one `--boards 2 --parallel` process, no hash check
  differing. The network board's options are part of the build's id for
  network play (`tools::build_id`), so machines with different ones can't
  join each other ("a different game or build", tested with
  `--net-old-link` on one side).
- **The Communication error: each cabinet's view of the table (2026-11-16;
  `CommBoardOptions::ring_second_pass` and `slave_table_late`, both on by
  default; `gamerun --net-ring-pass off --net-slave-late off` for the ring
  model as it was).** Players' reports (preview6 and before, issues 32 and
  33) showed "Communication error !! Please call service staff. (code:
  0x 1)" at an area change. Report 3612 (two cabinets, LAN) replays to it
  exactly (`gamerun --net-replay`, every recorded RAM hash before it the
  same): the game's own check of the cabinets against each other
  (`0x74458`, bit 0 "incoherent Gpos": the 12 entries at node `+0x114` of a
  cabinet's own node and its copy of the other's must agree) failed after
  an area change.
  What the game needs: each cabinet reads every node, its own too, from
  what came over the link (`0xC0001908` and on, a node's part `0xC00` a
  slot); the shared world is the same on every cabinet count for count (page
  hashes of two cabinets' RAM by logic count: every shared page equal at
  every count, both models below), but a mode change (`0x4B4C0`, from the
  main loop) is taken from what the link shows, and the master runs a logic
  count ahead of the slaves. So every cabinet has to see the same nodes at
  the same count of its own: a slave the table the master saw a count
  before, one exchange later. The ring model gave a slave the master's part
  of this exchange (a count fresher than the master's own view of itself)
  and its own of the one before (as the master saw it): usually harmless,
  but at an area change a slave's player set off the cabinets switched a
  count apart, wrote their positions at different counts, and Gpos failed.
  Tried first and withdrawn: every cabinet the whole table of the same
  exchange (as Supermodel's `SimNetBoard`: `ring_second_pass` alone). It
  fixed report 3612 and passed every test suite, but replaying preview6's
  40 problem-bundle games (`Z:\Emu\spikeout-reports\replay`, gamerun
  `--net-replay` of each game's recording, on-screen errors watched)
  showed 9 games with the error where the ring model had 2: with views
  equal by frame the cabinets switched in the same frame, a count apart.
  The model now: the master passes the data frame that comes back round
  (every node's part of this exchange) on once more, as a packet of the
  emulation's own (`m3::ring_pass`: a magic, the hop, the data frame's
  receive offset, size and node's part), each slave putting it into the
  table it is building (no IRQ, the firmware not involved) and passing it
  on, the master dropping it when it comes back; a slave's main board is
  shown that table at the next data frame (`CommBoard::late_`, in save
  states, `kStateFormat` 3, and rollback's snapshots). The 40 games:

  | link | games with the Communication error |
  |---|---|
  | ring model (preview6) | 2 (report 3612 at 27480; a "hang" report's game at 217470, unreported) |
  | every cabinet the same exchange (withdrawn) | 9 |
  | every cabinet the master's view at the same count (now) | 0 |

  The ring model's two, replayed as they were (every recorded RAM hash the
  same up to the error), run to their recordings' ends with no error now.
  Then the next 82 games (preview6's reports to 2026-11-17, each game's
  longest recording): the ring model 7 with the error (frames 8190 to
  289650; three bundles reported it, four were reported as a hang, a stall
  or a desync), now 0; every one of the 82 ran to its end both ways.
  The cabinets' counts keep the ring model's relation (the master a count
  ahead), so one board a PC's hand-backs (`tools/one_board.hpp`, `ahead`)
  are unchanged. Part of the build's id for network play.
- **The link's table by the counts (2026-11-19;
  `CommBoardOptions::count_matched`, on by default; `gamerun
  --net-count-match off` for the slave table above).** Preview7 still
  showed the Communication error (report 5139, two cabinets: at frame
  65455, code 1, Gpos). Cause: the master's count lost its lead. The
  game's per-frame vblank wait is in its 2D scroll update (`0x50834`,
  at `0x5099C`): it waits only if no video interrupt has come since its
  last call, and only that wait clears the interrupt count, so once a
  frame's work before it runs past the vblank, the wait is skipped for
  good and the frame is paced by the main loop's other wait
  (`0x36EAC`): one vblank lost. In report 5139 the master's player was
  out at 59267 (its frames' work grew); from then the counts were equal,
  and the slave table (always one exchange late) showed the slave each
  mode change a count late. It's a race built into the game (tolerated:
  the link's wait rule allows a count of gap), so real cabinets can lose
  a vblank too; the link has to be right whatever the gap.
  The model now: each board keeps the last 6 exchanges' whole tables
  (every node's part of one exchange: the master's from its data frame
  come back round, a slave's from its data frame and the second pass,
  whose header now carries the ring's cabinets and the master's count),
  each marked with the master's count; the main board, reading the other
  nodes (`0xC0000D00` on), is shown the newest whole table whose master
  count is the count this cabinet last wrote (its part's header `+0x1C`),
  else the newest whole one with an earlier count, else what came. Two
  cabinets at one count see one table, the master a count ahead or not;
  3 and 4 cabinets alike (a middle cabinet's later nodes from the second
  pass). Measured on report 5139: from its state at 65200 the slave
  table gives the error at 65460 on both cabinets, the counts' table
  none (the master's 259 reads all of its count, the slave's 258 of
  259); the whole game (65,457 frames) runs to its end with no error.
  Every report game replayed (144, 132 of them four cabinets): no
  Communication error (the slave table: 5139's alone).
  Each part is shown whole from its table, not only its header and
  records (the 576 words `link_frame` takes each frame): the part's last
  0x300 bytes carry the area state a joining cabinet copies (`0x6E7C4`,
  from the master's part at `+0x900` into `0x365000`) when the master's
  header asks for it. Shown from the bank as it came, the first try's
  middle cabinet of three (power-on, the third player in at 4,600) saw the
  request at its count and the area state of a later exchange, already
  cleared: it copied zeros, and the next area start stopped on "Area init
  not complete." (`0x59E0C`, frame 6,270; the slave table and the old
  link both delay the whole part, so neither shows it). The tables keep
  how much of each part came (a four-cabinet ring's come-back is a byte
  short of four parts: that byte from the bank).
  While the cabinets aren't linked in play (each its own only active
  node, `0x14002C`) their counts drift apart freely (59 at frame 26000)
  and a slave's reads find no table of its count: then what came, or the
  newest table, as the game doesn't compare the cabinets there. In save
  states (`kStateFormat` 4; format 3's load with no tables, the data as
  it came until the next whole table) and rollback's snapshots. Part of
  the build's id for network play.
  How to judge it (2026-11-25): a report game's replay checks itself
  against the RAM hashes in its recording ("N RAM checks as recorded, M
  differed"). On a link other than the one it was played on it differs
  from early on (often frame 720), and from then the recorded inputs
  drive a different game: an error thousands of frames later, or none,
  says little (the "144 games, no error" above was such evidence). The test
  that counts: games that replay exactly on the link they were played
  on up to the error, the state saved 600 frames before it, the last
  stretch run on each link. 8 of the 13 Communication-error reports of
  2026-11-18..24 replay exactly on preview7's link (every RAM check the
  same, the error at the reported frame); from their states preview7's
  link shows the error again in all 8, this link in 4. Tried then
  (2026-11-25), judged the same way: a table shown as soon as it is
  whole (not from the next data frame) stops 3 more (7 of 8), but what it
  shows then depends on when within a frame a table's last part comes,
  which a one-board machine's made cabinets send at other moments than a
  real cabinet: a three-player game with a player gone parted between
  machines (tools/onepc-net-tests.ps1 leave3, vanish3). Not taken; the
  open problem for this link: a showing point as early, independent of
  that timing. Two others changed nothing (the area state at power-on as
  it came; the table kept from the main board's copy of the parts to the
  frame's end): 4 of 8 either way.
- **Enemies' empty slots (2026-12-12; `m3::games::reset_empty_enemies`, on
  by default in linked games; `gamerun --slot-reset off` or
  `SPIKEOUT_NO_SLOT_RESET=1` for the arcade's behaviour).** A change to the
  game, not the hardware: a fault of the game's own that real linked
  cabinets should have too (its code, read; not seen on real ones). An
  enemy that dies leaves its object (0x1B0000 + 0x4000 * n) as it was but
  for its first word (0x52150), and a cabinet joining a game is sent the
  living ones only: its empty slots keep what its own game left there. A
  player's move with no enemy in reach takes the first slot as its target
  (0x539E4), and some moves look at the target's state (+0x44): the
  cabinets choose different moves and the game stops with "Communication
  error". Issue 53's four-cabinet game, replayed: the error at frame
  139,830 on every board as reported; that one byte made equal, none.
  Now, where linked cabinets come level (an area's start 0x59C7C, a
  joining cabinet's 0x59D78, the others' side of a join within an area
  0x72684), every empty slot is made the same: cleared as a new enemy's
  set-up clears it (0x1E3D8), its number (+0x04), its number among the
  characters (+0x72) and its pointer to its own places (+0x1700) kept, as
  the game still reads those of an empty one, its places far away, and
  +0x3F22/+0x3F24 cleared, which a set-up leaves to a new enemy. A single
  cabinet's game is the same, byte for byte. One board's side runs do it
  too (some of these are each cabinet's own: `kCharacterOwn`). Recordings
  made before it replay without it (`net_record.hpp`, version 3).
- **The link as the hardware does it (2026-11-25;
  `CommBoardOptions::cut_through`, on by default; `gamerun
  --net-cut-through off` for the count-matched link above).** The
  second pass, the slave table and the tables by the counts were all our
  own, each found from replays, each fixing some games and breaking
  others. The firmware says what the chip does (the private link study):
  the data frame's receive area lies inside its send area (out from
  `0x100`, `0x3200` bytes; in at `0xD00`, `0x2FFF` bytes: right after
  the node's own part), so the chip passes on what it receives as it
  receives it (cut-through), each node putting its own part in front.
  The master relays too: after its own part, the stream come back round.
  So every cabinet gets every node's part of the same exchange within one
  tick, and nothing needs a second pass. What comes in lands in the bank
  the 68000 has selected, and the main board sees it after the next
  tick's bank flip (the firmware's IRQ 5 handler, every tick once the
  link is up), so what it reads changes only at the ticks: when within a
  tick a part arrived doesn't matter (a one-board machine's made cabinets
  send at other moments than a real one, and see the same).
  Emulated a part at a time: a node's own part as a plain packet (a data
  frame's start), the relay as packets of the emulation's own
  (`m3::kStreamMagic`, their offset in the stream), each sent once it has
  come in and the wire allows; transmit complete once the frame's whole
  length has gone, receive complete once its length is in.
  With it the cabinets run at the same count (the game reads each node's
  record for `frame_count - 2` and waits when a node's header is further
  behind: built for exactly this two-tick latency); the old model's
  master ran a count ahead because data frames were shown at once.
  Judged on the 8 exact near-error replays (above): preview7's link 8
  errors, the count-matched link 4 (cabinets stalling in the link's wait
  before it: 191705's slave ran 576 of 900 frames, 38 waits on another),
  this link none, including 192615, which every earlier link failed;
  every board's logic ran ~896 of the 900 frames, one wait each where the
  link model changed under the loaded state. In save states
  (`kStateFormat` 5; format 4's load with no stream on its way) and
  rollback's snapshots; part of the build's id.
  One board a PC had the old lead built in (a made master a count ahead
  of the staying board, a made slave a count behind: side runs' counts,
  where a shadow stops, the offline shadow started a frame after the
  staying board's state): now `tools::one_board::master_lead(link)`, 0
  on this link, 1 on the one before. The offline shadow (gamerun
  `--one-board-shadow`, from the staying board's own state) starts in the
  same frame as that state, mid-frame (the waiting board looks for it
  after each meeting and skips the one meeting it already passed:
  `Board::skip_meeting`), with the made cabinet's link of the count made
  then (`Cabinets::shadow_now`: a block shows only at the next tick, so
  made sooner in the frame it is the same). The camera recording the
  offline tests use (`build/onepc/cam3.rec`) is made again on this link
  (`--camera-record 1:FILE` over the reference run).
  Found on the way, both the made cabinets' own (any link): a cabinet's
  vblank count (`0x100038`, which decides whether its 2D scroll update
  waits for the vblank or has skipped the wait for good) was the staying
  board's in side runs; now one of a made cabinet's own variables, one
  vblank a frame (taken by its tasks' wait, else added at the frame's
  end, for every cabinet whose own variables run, made yet or not; a
  seed counting on gets the vblank it is still to see). And an offline
  shadow keeps its own board's time base (each board's runs at its own
  offset; the game keeps readings of it), its decrementer moved with it.
  What an offline shadow can't have is the other board's CPU timing
  within a frame (it goes on from the staying board's instruction
  boundaries, 2-7 cycles off; the old link's passed by luck, 3 off), so
  `slave-apart` takes its shadow from the real board's state instead, as
  network play does (`gamerun --board-state B@FRAME FILE` in the
  reference run, `--one-board-shadow-state FILE`: loaded by the network
  path, `load_remote_shadow`); the other offline shadow tests keep the
  approximation, which they pass.
  Tests on this link (2026-11-25): tools/onepc-tests.ps1 18/18 (the four
  four-cabinet ones run apart: started with the rest they run out of
  memory), onepc-net-tests.ps1 all, -LeaverFirst leave3/vanish3,
  spectate-tests.ps1 6/6, the 12 internet cases (every case the same; the
  one-board cases smoother than the count-matched link's: oneboard-rb's
  gaps 166/285/90 ms down to 99/91/65), the link's own cost none
  measurable (two and four boards, old against new, back to back: within
  the machine's spread).
- **How late a packet may arrive (measured 2026-10-25, with IRQ 5 once a
  frame and the wire at 4 MB/s: the limit is to measure again).** The real link is
  a cable, so a packet takes next to no time; ours adds a delay in game
  time (`--link-latency`, at least a slice with `--parallel`). Two boards,
  `--parallel --no-2d --no-sound`, about 3,880 frames: with 0, 1, 3 or 4 ms
  one way the ring comes up and attract mode plays (about 7,100 packets
  each way); with 5 or 6 ms the ring comes up but both games stay on
  NETWORK CHECKING (TWO PROCESSORS DETECTED); with 8, 12 and 17 ms
  exchanges are missed (6,234, 4,408, 2,575 packets). The firmware makes
  several round trips each frame (the master's small frame, the slave's
  answer, the data frames), all within a tick. So a link carried over a
  network (Mode A, `netplay.md`) has about 4 ms of game time to spare,
  which is why local network play goes through Mode B first (owner's
  decision, 2026-10-25).
- **Linked cabinets with different settings (measured 2026-10-25,
  `gamerun --boards 2 --parallel --eeprom 0:A --eeprom 1:B`, 3,100
  frames).** Each cabinet reads its own settings EEPROM into its own copy
  (RAM `0x10018C`, at frame 19) and nothing overwrites it later. A slave
  set to Hardest under a Normal master, or one on free play: the link comes
  up and runs exactly as with equal settings (the same 5,600 packets each
  way), each keeping its own. A different **country** (export and Japan,
  either way round): the slave stops on NETWORK CHECKING with **COUNTRY
  SETTING DIFFERENT** and the master plays on alone (both Japan: linked
  as usual). So the game requires the same country on every cabinet.
  In a 2-player game (both players in at frames 1300-1400, then idle;
  pictures of both cabinets every 250 frames to 4,941):
  - **Difficulty follows the master,** for both cabinets: every run is the
    same to the pixel up to frame 3,500; from 4,000 a Hardest slave under a
    Normal master gives exactly the both-Normal pictures, and a Hardest
    master over a Normal slave exactly the both-Hardest ones (other enemies
    on screen), on both screens.
  - **Coins and free play are each cabinet's own:** a slave on free play
    (FREE PLAY on its screen) lets its player start with no coin, and the
    game is then the same as both players paying; a master on free play
    over a slave on coins starts its own player free, while the slave, its
    player with no coin, stays on "Waiting for your collaboration" with
    CREDIT(S) 0 and the team goes on without it.
- **Network play (Mode B, 2026-10-25; `netplay.md`), what differs from
  linked cabinets:**
  - The link between the boards is the in-process one at `--parallel`'s
    timing: a packet a slice (8 lines, about 0.33 ms) late, where a cable
    takes next to nothing; the game runs the same with up to 4 ms (above).
  - A player's controls reach the boards `input delay` frames after they
    were pressed: 0 by default, as the arcade (read at the end of a frame
    for the next); 1-4 or Auto are the player's choice, for slower
    networks (an enhancement, off by default).
  - Each board starts from its own player's cabinet (settings EEPROM and
    backup RAM, owner's choice), as linked cabinets do; every machine has
    all of them. The one change: the country is the host's on every board,
    since the game won't link cabinets of different countries (above);
    each player's own is put back when their board is kept after the game.
    The clock is the host's for every board. Proven with `gamerun`: a
    Hardest host and a free-play joiner give the same reports and sound as
    one process with `--eeprom 0:hardest --eeprom 1:free`; a Japan joiner
    under an export host links and plays as two export cabinets.
  - A player who drops stands idle (owner's decision); a real cabinet
    pulled off the link makes the others show the link's error.
  - Every cabinet of a game is powered on at the start, as in an arcade,
    whether a player has it or not; one nobody has stands in attract mode
    (its inputs none) until a player joins the game in progress and takes
    it over, as one walks up to a cabinet and puts a coin in. A cabinet
    taken so is played as it was set up, not from the joiner's own
    settings (it was running already). The link's cabinets are fixed at
    the start, since the game counts them as it boots.
  - In a network game the menu doesn't pause the game (the others play on).
- **Save states of linked boards** (not hardware: how the link between
  boards in one process is kept). Each board saves at its own point, the
  first block it can resume at after the frame ends, and the ring's part
  holds the packets on their way between those points (numbered on each
  link; a receiver that had already taken in packets its sender sends
  after its point drops them when they come again). `gamerun --boards 2`
  saved at frame 1000, loaded and saved again at 1500, gives the same
  file, byte for byte, as a run straight to 1500, taking turns and
  `--parallel` alike; a single board's state is unchanged (the same bytes
  as before). At the end of a frame the link's exchange is over, so those
  files have no packets on their way; a unit test saves the two ends at
  different points, either way round, and checks both paths.
- **A lone cabinet** with the default settings uploads the firmware,
  checks the board and keeps it in reset; the link vectors are never
  installed. The link setting is the byte at `0x10019E` (`-32354(r13)`; the
  test menu steps it 0-2, 0 being stand-alone): with
  `gamerun --poke 10019E=1@0:2000` the game starts the board, shows
  "NETWORK CHECKING / THIS IS MASTER SITE", brings the ring of one up
  (status 1 `0x2021`) and plays as a linked master.

### Open: a player joining as the leader's time runs out (2026-11-02)

Two linked boards (`gamerun --boards 2 --parallel`, both with the owner's
settings EEPROM: `--eeprom`), player 1 alone in the game from 1,300 (beat
every 8 frames), player 2 coin 9,000, start 9,100: at 9,300 player 2 is on
the select screen and player 1's TIME OVER comes; player 2's cabinet then
goes into the stage and stays there, its timer at 90, its buttons doing
nothing, through player 1's continue, game over and attract (frame 12,000
the same). With the game's default settings (a blank EEPROM) player 1's
time hadn't run out by 9,000 and player 2 played (930 points by 12,000).
Network play gives the same pictures (docs/netplay.md, "Joining in
progress: the wait"). Not known: whether a real pair of cabinets does this
or the link's emulation (the network board model) does. Needs the arcade,
or Supermodel with two linked instances, on the same timing.

## Controls (the window)

**Input delay (2026-11-10).** A player's report: the controls didn't feel like the arcade's, Supermodel's or
Model 3-Vulkan's. Measured in the window: each frame ran with the keys and pads read after the frame before was
shown, about 15 ms earlier, and each finished frame was then held until its time before it was shown (about 12 ms):
about 1.5 frames (25-30 ms) more than Supermodel, Model 3-Vulkan and vf3-recomp, which read the inputs, run the
frame and show it at once. Now the window reads them just before each frame starts (`Shared::next_due`, 1.5 ms
ahead: measured 1.6 ms old when the game takes them) and each frame is shown as soon as it is made, then held; the
game's speed is the same 57.524 Hz (57.52 measured), the sound's commands sent at the frame's time as before.
`SPIKEOUT_EARLY_INPUTS=1` brings the old order back (tests: the picture held, then shown, the inputs read after it). Supermodel's own default (GPUMultiThreaded)
draws each frame during the next, a frame later again; with it off it is as ours. Not changed: mailbox presenting.
Measured (the owner's PC, 99.9 Hz screen, the same build both ways, 30 presses each): the test menu's cursor moved
on screen 39 ms (29-54) after F1 reached the window, against 77 ms (59-83) in the old order; the keys sent as window
messages to the game's window only, its pixels read from the screen about every millisecond. Supermodel wasn't
measured (it reads the keyboard itself, not the window's messages; it ran at 47 frames a second there).
Network play: the inputs of each frame go to the session the same way (nothing out of step), a frame sooner.

**The left stick (2026-11-10).** Each axis counted past half its reach (diagonals over 31 degrees of the circle,
straight directions over 59); Supermodel's axes as switches need two-thirds (diagonals over 5 degrees on a round
stick). Now the stick is an 8-way lever: past a round dead zone of 30%, eight equal 45-degree slices
(`stick_directions` in tools/spikeout.cpp), as an arcade lever's gate. The d-pad and keys are unchanged.
