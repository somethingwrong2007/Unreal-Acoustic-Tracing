# Acoustic Tracing (UE Plugin)

Real-time, CPU-only acoustic tracing for Unreal Engine. It computes early
reflections and a parametric late-reverb estimate for sounds in dynamic,
geometry-rich environments, updating continuously as the listener and sounds
move.

---

## What it does

- Listener-centric ray tracing over a uniform sphere (`RayCount` rays).
- Up to **4 reflection bounces** per ray (1st/2nd/3rd/4th order paths).
- **Early reflections** are rendered as discrete taps through a custom
  spatializer delay line (per-ear delay/pan/gain).
- **Late reverb** is estimated per sound (RT60 + gain) and routed into three
  reverb submixes (short / mid / long tails).
- Physics-based **indoor/outdoor detection**: enclosure fraction, coherent
  directional coverage, ceiling evidence, and temporal smoothing decide how
  strongly reflections and reverb are sent.
- **Movement-adaptive trace rate** (25 Hz full speed, ~10 Hz when idle) and
  **predictive position tracing** (kinematic extrapolation with a wall-clamping
  safety trace) keep moving sounds accurate without wasting CPU.
- Acoustic materials can be assigned per sound-material asset, per primitive
  component, or directly on a **StaticMesh asset** (shared by all instances).
- Masked + two-sided materials (fences, grilles) are auto-detected as
  acoustically transparent, with a physical enclosure/thickness heuristic.

The reverb estimation borrows methodology from Steam Audio (energy histogram,
EDC-based RT60 with a Sabine room-model fallback, cross-frame energy-field
accumulation) and the data flow of common hardware-tracing audio plugins, but is
implemented entirely on CPU collision queries.

---

## Requirements

- Unreal Engine **5.8**
- Windows 64-bit (`Win64` platform)

---

## Installation

1. Copy the `AcousticTracing` folder into your project's `Plugins` directory.
2. Enable `AcousticTracing` in your `.uproject` (the editor will prompt you to
   rebuild).
3. Build the **Editor** target (not just the Game target) so both the runtime
   module and the editor module (`AcousticTracingEditor`, right-click menu
   integration) are compiled. Restart the editor after the build.

---

## Quick start

### 1. Enable the plugin and verify its defaults

Open **Project Settings → Plugins → Acoustic Tracing** (category
*Acoustic Tracing*) and confirm:

- **Enabled** is checked.
- Under **Reverb Submixes**, the Short / Mid / Long paths point at the submixes
  shipped with the plugin:
  `/AcousticTracing/SoundEffects/AudioTracingSubMixShortTail`,
  `...MidTail`, `...LongTail`. If these fields are empty (an old config
  override), clear the corresponding keys from `DefaultGame.ini` and reopen the
  editor so the defaults apply.

The plugin is a world subsystem — it starts tracing automatically in any level
that has an audio listener (a Player Controller) and at least one qualifying
sound. Nothing needs to be placed in the level.

### 2. Make a sound traceable

Tracing is driven by the sound's **Attenuation** asset, not by the sound asset
itself. For every sound you want to affect (gunshots, impacts, motors, other
vehicles, ambient emitters):

1. Create (or reuse) a `SoundAttenuation` asset.
2. In its details:
   - Turn **Attenuation** on.
   - Under *Spatialization*: enable **Spatialization**, set **Spatialization
     Algorithm = HRTF**.
   - Enable **Source Data Override**.
3. Assign that attenuation asset to the sound:
   - **Sound asset**: set *Attenuation Settings* on the `USoundBase`.
   - **Audio Component / MetaSound source**: override the attenuation on the
     component (`Attenuation Settings → Override Attenuation`) and enable the
     two flags there as well.
   - If you play a sound with an *attenuation settings override* that keeps
     these two flags, it is traced too.

Only active sounds whose attenuation uses HRTF spatialization **and** source
data override are traced — anything else (no attenuation, another spatialization
algorithm, no override) is ignored and plays normally, which also gives you a
cheap way to exclude unimportant ambience from the tracing budget.

Both one-shots (first shot of a burst included) and looping sources are
supported. The tracer keeps up to `MaxActiveSoundSources` nearest qualifying
sounds.

### 3. Assign acoustic materials (optional, recommended)

Without any assignment, every surface uses the *Fallback* values from the
project settings. To make surfaces behave differently:

- **One mesh asset, all instances** (easiest): select the `StaticMesh` in the
  Content Browser → right-click → **Acoustic Tracing → Assign Acoustic Sound
  Material...** → pick a material → OK. Multi-select works. (You can also open
  the mesh → Details → Advanced → Asset User Data → "+" → Acoustic Sound
  Material.)
- **One primitive only**: add an `AcousticSoundMaterialComponent` to that
  `StaticMeshComponent` and set its material (or fill the custom values
  directly).
- Create materials under *Miscellaneous → Data Asset → Acoustic Sound
  Material* (see the preset table in the *Acoustic materials* section).

Per-instance component values win over mesh-asset values, which win over the
fallbacks.

### 4. Verify in-game

Run these in the game console (during PIE or a packaged build):

- `AcousticTracing.ShowDebug 1` — draws the traced reflection taps, multi-bounce
  chains and (when prediction is on) the predicted sound positions.
- `AcousticTracing.LogTaps 1` — logs per-sound `RT60`, `ReverbGain`,
  `frac/ceil/cov/conf` (enclosure metrics), `scale` and the tap list once per
  second.

Sane indoor values to look for: `scale` near 1.0 inside a room, near 0.15 in an
open field, `ReverbGain` in the −3…0 dB range indoors, and a stable `RT60` after
the first few frames. If nothing is traced at all, re-check step 2.

Use `AcousticTracing.Enabled 0` / `1` to A/B the difference live.

### 5. Tune for your content

Good starting points, then adjust from the *Project settings reference* below:

| Scene type | Ray Count | Max Reflection Depth | Notes |
| --- | --- | --- | --- |
| Small rooms / corridors | 32–48 | 2 | Depth 2 fills in the early tail. |
| Large halls / gyms | 48 | 2–3 | The frame accumulator stabilizes RT60. |
| Open outdoor gameplay | 24–32 | 1–2 | Enclosure detection suppresses false room reverb. |
| CPU-sensitive builds | 24 | 1–2 | Adaptive rate + prediction already reduce cost. |

If an individual sound sounds wrong, start from its volume and attenuation curve
first — the plugin intentionally leaves the direct path to the engine's own
attenuation.

---

## Project settings reference

Located under **Project Settings → Plugins → Acoustic Tracing**.

### Tracing

| Setting | Default | Description |
| --- | --- | --- |
| Enabled | true | Master switch (console override available). |
| Ray Count | 48 | Rays per trace frame (4–128). 32 is a good middle ground; 24 is usable but noisier. |
| Max Reflection Depth | 1 | 0–4. 1 = first bounce only; 2 adds second-order paths; 3–4 add deeper bounce chains. |
| Max Trace Time (s) | 0.15 | Per-ray budget (~51 m at default sound speed). |
| Min Update Interval (s) | 0.04 | Full-rate trace interval (25 Hz). |
| Max Active Sound Sources | 8 | Sounds are sorted by distance and truncated to this budget. |
| Trace Channel | Visibility | Collision channel used for all ray casts. |
| Trace Complex | false | Complex (render-mesh) vs simple collision. |
| Trace Direct Occlusion | false | Extra hit tests for direct-path occlusion. |
| Auto-Detect Masked Transparency | true | Treat masked + two-sided materials (fences/grilles) as transparent. Disable if your walls use such materials. |

### Performance

| Setting | Default | Description |
| --- | --- | --- |
| Adaptive Trace Rate | true | Full rate during motion, slower when idle. |
| Adaptive Rate Max Slowdown | 2.5 | Idle interval multiplier (0.04 s × 2.5 = 10 Hz floor). |
| Adaptive Rate Fast Speed (cm/s) | 300 | Motion above this runs at the full interval. |
| Predictive Position Tracing | true | Kinematic extrapolation of moving sounds. |
| Prediction Time (s) | 0.05 | How far ahead to predict. |
| Prediction Wall Backoff (cm) | 15 | How far to pull the predicted position back from a wall. |

### Acoustics

| Setting | Default | Description |
| --- | --- | --- |
| Speed of Sound (cm/s) | 34300 | Used for delays and trace distance. |
| Listener Head Width (cm) | 30 | Inter-aural distance for tap panning. |
| Early Reflection Max Count | 10 | Maximum discrete early taps. |
| Direct / Early / Reverb Gain (dB) | 0 / 0 / 5 | Master level trims. |
| Reverb Time Multiplier | 1 | Scales the estimated RT60 before band routing. |
| Fallback Reflection / Scattering / Absorption | 0.9 / 0.2 / 0.15 | Used when a surface has no assigned acoustic material. |
| Min Reflection Distance (cm) | 30 | Paths shorter than this are ignored. |
| Min Reflection Volume | 0.01 | Taps below this energy are dropped. |
| Reflection Volume Cap | 1.0 | Clamps the summed early-reflection level. |
| Custom Primitive Data Start Index | 0 | Where acoustic values are packed in custom primitive data. |

### Reverb Submixes

Short / Mid / Long submix soft paths. The plugin reads each submix's
`SubmixEffectReverb` `DecayTime` to derive the band boundaries, then routes each
sound's send between the bands from its estimated RT60.

---

## Acoustic materials

Three ways to give a surface acoustic properties (priority: per-instance
component data → mesh-asset user data → project fallback):

1. **Sound material asset** — `UAcousticSoundMaterial` (right-click →
   *Miscellaneous → Data Asset → Acoustic Sound Material*), with three values:
   - **Reflection Factor** (0–1): reflected energy fraction.
   - **Scattering Factor** (0–1): 0 = mirror, 1 = fully diffuse.
   - **Absorption Coefficient** (0–1): energy removed per bounce
     (Steam-Audio-style surface absorption).
2. **Per-primitive** — attach `UAcousticSoundMaterialComponent` to a
   `StaticMeshComponent` and set its material (or fill custom values). The
   component writes the values into the primitive's custom primitive data.
3. **Per mesh asset** (all instances) — open the `StaticMesh` asset →
   **Details → Advanced → Asset User Data → "+" → Acoustic Sound Material**, or
   right-click one or many meshes in the Content Browser →
   **Acoustic Tracing → Assign Acoustic Sound Material...**. You can also call
   `UAcousticTracingBlueprintLibrary::AssignMeshAcousticMaterial` from a
   Blueprint.

Suggested preset values:

| Material | Reflection | Scattering | Absorption |
| --- | --- | --- | --- |
| Concrete | 0.85 | 0.10 | 0.15 |
| Brick | 0.80 | 0.15 | 0.20 |
| Wood | 0.75 | 0.15 | 0.25 |
| Metal (sheet / iron shed) | 0.90 | 0.05 | 0.10 |
| Glass | 0.85 | 0.05 | 0.15 |
| Drywall | 0.80 | 0.10 | 0.20 |
| Carpet | 0.50 | 0.40 | 0.50 |
| Acoustic panel | 0.25 | 0.50 | 0.75 |
| Default fallback | 0.90 | 0.20 | 0.15 |

Reflection × (1 − Absorption) is the energy retained after one bounce, so metal
stays bright and acoustic panels die quickly.

---

## How it works (short version)

Each trace frame casts `RayCount` rays from the listener in fixed world-space
directions. First hits are shared by all active sounds; every hit is evaluated
against each sound (next-event style) with material absorption/scattering and
path attenuation. Second-to-fourth bounce rays are traced asynchronously in
stages, each from the previous hit along its mirror direction.

Early taps are formed by clustering reflected paths by direction. Late reverb
comes from an energy-time histogram per sound:

- An EDC (energy decay curve) regression estimates RT60; long tails that never
  decay enough inside the histogram fall back to a Sabine room model from the
  measured mean free path.
- The reverb **gain** is driven by the absolute reflected energy captured per
  ray (open fields naturally produce little), plus an enclosure-based boost.
- The per-frame histogram is accumulated across frames (sliding average with
  fast restart on room transitions or transient energy surges), which removes
  ray noise.

An enclosure confidence (hit fraction + roof/sky coverage + coherent directional
coverage, with temporal easing) scales both the early reflections and the reverb
send, which is what keeps open fields, eaves and tree lines from sounding like
rooms while real rooms stay full.

---

## Console commands

| Command | Effect |
| --- | --- |
| `AcousticTracing.Enabled 1` / `0` | Force tracing on / off at runtime. |
| `AcousticTracing.Enabled -1` | Back to the project setting. |
| `AcousticTracing.ShowDebug 1` | Draw traced paths and per-sound markers. |
| `AcousticTracing.LogTaps 1` | Log per-sound RT60, gain, enclosure metrics and taps once per second. |

Disabling tracing while a sound is playing pushes a cleared update so existing
reflections/reverb fade out instead of ringing forever.

### Debug visualization legend

- **Arrows (listener → virtual source)**: early-reflection taps, colored by
  volume (green = loud → red = quiet).
- **Bounce chains** (thin polylines beyond the first hit): yellow = 2nd bounce,
  orange = 3rd, red = 4th. First-order paths are already visible via the tap
  arrows, so they are not drawn.
- **Emitter markers**: with predictive tracing, green crosshairs = predicted
  sound position, yellow = actual gathered position (yellow line shows the
  prediction vector). Without prediction, cyan = sound position.

---

## Performance notes

- The dominant cost is the async collision queries: 48 rays × up to 25 Hz, plus
  staged deeper bounces. Per-frame CPU math (clustering, paths, histograms) is
  small and runs in parallel over sounds.
- Full rate is 25 Hz and drops to ~10 Hz when the listener and sounds barely
  move. A brand-new sound forces an immediate trace so the first shot/impact is
  not starved of reverb.
- Each extra bounce depth adds one async round trip (~1 frame of pipeline
  latency). Depth 2–3 is the recommended range for fast flight; depth 4 is best
  for mostly static indoor scenes.

---

## Troubleshooting

- **No reverb at all** — check `AcousticTracing.Enabled`/project setting, that
  the sound's attenuation uses HRTF + source data override, and that the reverb
  submix paths in the settings are valid. Run `AcousticTracing.LogTaps 1` and
  look at `scale` (should be near 1.0 indoors) and `ReverbGain`.
- **First transient (e.g. first gunshot) sounds drier** — the first traced data
  arrives one trace/pipeline round trip after the sound starts. The plugin
  already snaps reverb sends on the first frame, restarts the energy
  accumulator on energy surges, and forces an immediate trace for new sounds;
  remaining latency is the async pipeline itself.
- **Masked materials pass through solid walls** — disable *Auto-Detect Masked
  Transparency* or assign materials explicitly.
- **Right-click menu missing** — the editor module must be compiled into the
  **Editor** target and the editor restarted (menu registration happens at
  startup; hot reload is not enough).
- **Acoustic Sound Material missing from Asset User Data "+" menu** — same:
  rebuild the Editor target and fully restart the editor.

---

## Content

- `/AcousticTracing/SoundEffects/AudioTracingSubMixShortTail.uasset`
- `/AcousticTracing/SoundEffects/AudioTracingSubMixMidTail.uasset`
- `/AcousticTracing/SoundEffects/AudioTracingSubMixLongTail.uasset`

These standard submixes carry a `SubmixEffectReverb` and are referenced by the
default project settings. Replace them with your own if desired.

---

## Modules

- `AcousticTracing` — runtime module (settings, tracing, material system,
  spatializer, source-data-override).
- `AcousticTracingEditor` — editor integration (StaticMesh context menu for
  assigning acoustic materials to mesh assets).
