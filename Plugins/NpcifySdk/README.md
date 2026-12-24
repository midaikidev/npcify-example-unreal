# Npcify Unreal SDK (`NpcifySdk`)

<!-- public:start -->
Unreal Engine 5 C++ & Blueprint plugin (`NpcifySdk.uplugin`) for embedding Npcify AI characters into Unreal Engine 5.3+ 3D games.

## Features

- **NPCP v1.0 Binary Performance Codec (`FNpcifyProtocol`, `FNpcifySchemaMapper`)**: Native C++17 implementation of the 24-byte NPCP envelope, IEEE 802.3 CRC-32 validation, bounded GZip decompression, and strict MessagePack wire validation.
- **Offline Baked Conversations (`FNpcifyBakedConversation`)**: Load `.npcp` baked conversation assets (`npcify.baked-conversation`) with embedded WAV/PCM audio, cycle/parent/option validation, and instant offline branching (`Start()`, `Select()`, `Reply()`, `Worldline()`).
- **Layered Facial Expression & Viseme Mixer (`FNpcifyFacialMixer`, `FNpcifyVisemePlayer`)**: Multi-layer blending (`Emotion`, `Viseme`, `Blink`, `Gaze`), exponential smoothing, blinks as people do ([Blinks](#blinks)), coarticulated viseme scheduling, and automatic alias resolution across VRM 1.0 (`aa`, `ih`, `ou`, `ee`, `oh`, `happy`), VRM 0.x (`A`, `I`, `U`, `E`, `O`, `Joy`), and ARKit/MetaHuman morph targets (`jawOpen`, `mouthSmileLeft`, `eyeBlinkLeft`, `Fcl_MTH_A`).
- **Unreal `UActorComponent` Integration (`UNpcifyCharacterComponent`)**:
  - Blueprint & C++ component (`Add Component > Npcify Character`).
  - Automatic binding to owner `USkeletalMeshComponent` morph targets and 3D spatial `UAudioComponent` (`USoundWaveProcedural`). See [Spatial Voice](#spatial-voice).
  - Voice input: push-to-talk with a key or your own input, or listening started by code. See [Voice Input](#voice-input).
  - Live motion: the generated body motion of each reply on a VRM skeleton, and `PrepareLiveMotion()`. See [Live Motion](#live-motion).
  - Streamed replies: a reply starts to play when the audio of its first block is complete, before the reply is complete. See [Streamed Replies](#streamed-replies).
  - Sight: the character sees the game viewport, a render target or a scene capture, and its replies use what it sees. See [Sight](#sight).
  - SDK player memory: `MemoryIdentifier` / `SetMemoryIdentifier` / `GetMemoryIdentifier` isolates memories per player when **SDK Player Memory** is enabled in **Export → Unreal**, or shares the character owner's **Dashboard → Memory** bucket when left empty (facts only; earlier chats are remembered only for a non-empty ID). Give each player a stable ID and start a new conversation when the player changes.
  - Fine-grained control: `LookAtActor`, `LookAtComponent`, `LookAtLocation`, `ClearLookAt`, `PlayAnimation`, `SetEmotion`, `PlayExpressionCue`, `Speak`, `Reply`, `StartBakedConversation`, `GetBoneTransform`, `GetMouthOpenness`.

## Installation

Download the latest plugin archive from `https://npcify.ai/sdk/unreal/latest` (or a specific version from `https://npcify.ai/sdk/unreal/app/0.13.0`) and extract it into your Unreal project's `Plugins/NpcifySdk` directory:

```bash
mkdir -p Plugins/NpcifySdk
curl -fL https://npcify.ai/sdk/unreal/latest | tar -xz -C Plugins/NpcifySdk --strip-components=1
```

Then add `"NpcifySdk"` to `PublicDependencyModuleNames` in your game module's `.Build.cs`.

## Quick Start (C++)

```cpp
#include "NpcifyCharacterComponent.h"

void AMyNpcCharacter::BeginPlay()
{
    Super::BeginPlay();

    NpcifyCharacter->Configure(
        TEXT("https://api.npcify.ai"),
        TEXT("<character-id>"),
        TEXT("<paste-your-scoped-api-key>")
    );

    NpcifyCharacter->RefreshAvatarBindings();
    NpcifyCharacter->LookAtActor(GetWorld()->GetFirstPlayerController()->GetPawn());
    NpcifyCharacter->SetEmotion(TEXT("happy"), 0.75f);
    NpcifyCharacter->PlayAnimation(TEXT("Greeting"), false);
    NpcifyCharacter->Speak(TEXT("Welcome to the citadel!"));
}
```

## Speech Audio and Conversations

- Speech audio arrives as MPEG bytes (baked conversations and streamed replies)
  or as a signed URL (the Actor result of a turn). The component downloads URL
  audio before the block or the staging starts and decodes MPEG with the
  bundled [minimp3](https://github.com/lieff/minimp3) (CC0) into a
  `USoundWaveProcedural`. WAV and raw PCM bytes also play.
- Since 0.11.0 all online turns use the Actor Protocol.
  The shared C++ player keeps the request ID when it reconnects.
- `ResetConversation()` stops speech and ignores late responses of the previous
  conversation. `OnConversationEnded` fires when the player picks an ending
  option of a baked conversation.
- `OnAnimationRequested(AnimationId, bLoop)` reports the animation cues of a
  staging; play them with your own animation assets. `bLoop` is true for the
  idle animation and for an animation that was made as a loop; play every
  other animation once. When you repeat a clip that ends in another pose than
  it starts, crossfade into the next cycle: a plain repeat jumps.
- The download URL of the character's idle animation
  (`/avatars/:id/animations/:idleAnimationId/download-url`) gives a copy of
  the VRMA that loops without a jump: when the clip ends in another pose than
  it starts (a gesture), its last quarter (at most one second) goes back to
  its first pose with its first velocity. Import that file for the looping
  idle asset. The other animations come as they are.

## Streamed Replies

Since 0.6.0 a reply plays while the server makes it, as in the Web SDK. The first
dialogue block plays when its audio is complete; the next blocks follow without
a gap and without a repeated block.

- **Actor Protocol** — Join the conversation room and connect a player
  before sending a line. The result arrives as an NPCP staging on
  `actor:line_result`. A lost socket or session (`actor:error`, a `stopped`
  status, the receipt `not_current`) and a busy turn (409, 502 to 504) send the
  line again with the same UUID and parent staging. The line ends with its
  result, a refusal (`ACTOR_LINE_TOO_LONG`, `ACTOR_LINE_REFUSED`,
  `ACTOR_ACCESS_DENIED`), a leave of the conversation (`ACTOR_SESSION_CLOSED`),
  or the time bounds of the Web SDK: 120 s from the send (`ACTOR_LINE_TIMEOUT`),
  25 s for a refused connect or a busy turn.
- **Audio:** the speech of a block arrives as MP3 chunks. When the chunks of a
  block are complete, the block can start (minimp3 decodes it). The last block
  can play while the server still aligns its lip-sync: later revisions add to
  its visemes and text timing. A block whose chunks did not arrive plays the
  stored audio of the Actor result.
- **Clock:** while the server aligns the last block, its estimated end can come
  before the end of its audio. The block then plays to the end of the audio that
  minimp3 decoded: the staging clock, and with it the live motion frames, runs
  on with the voice. The part without lip-sync has a neutral mouth until a later
  revision adds its visemes and text timing at the current time. At the end of
  its audio, a block that is not final waits for its final version, which ends
  it at its end time. The clock never goes back, and a block never starts again:
  when the clock already passed the new end, the next block starts at the
  current time and plays from its own start. At the end of the ready blocks the
  reply waits with a neutral mouth until the next block can play. The staging
  clock and the live motion frames wait too.
- **Events:** `OnSpeechStart` fires when the first block plays, with the text
  known at that time. `OnSpeechEnd` fires once, after the last block and when
  the reply options are known, so `GetCurrentReplyOptions()` gives them.
- **Recovery** — After a disconnect, the player rejoins the conversation.
  A stored reply can play from its final result without any streamed blocks.
  `StopSpeaking()` stops the current playback.
- **Failures:** the failed request is the failure of the turn, and `OnError`
  reports it. An `error` event of the stream only stops the reply earlier; the
  server does not send one for every failure. When the component retries the
  request and the server runs the turn again, the new run plays from its start.
  An older reply never plays over a newer one.
- **Options:** `bStreamReplies` disables early playback. All live turns still use Actor Protocol. The log category
  `LogNpcifyStream` reports when the first revision, the first audio and the
  playback of each streamed reply came, and the audio length of a pending block.
- **Own integrations:** a host of `FNpcifyCharacterRuntime` that plays the audio
  itself stops the voice of the current block on `OnSpeechStopped`. It gives the
  length of the decoded audio of each block that starts (`OnAudioBlock`) with
  `SetBlockAudioLength`; without it, the clock of a pending block waits at its
  estimated end. For each
  turn it calls `BeginTurnRequest` (its order goes to `BeginStreamTurn`),
  `NoteTurnRetry` before it sends the request again, `EndTurnRequest` when the
  request fails, and plays a result that `HandleTurnResult` gives back with
  `PlayTurnStaging` and the order.

## Voice Input

The player can talk to the character when its owner turned voice input on
(the STT tab of the character in the dashboard). The microphone records while the
player holds a key or a button; at the release the recording goes to the
server, and its text becomes the player's message. The component reads the
character's info when the conversation starts; with voice input off,
listening fails with `OnError` and nothing is recorded or sent.

- **Trigger:** set `PushToTalkKey` (for example `V` or a gamepad button), or
  call `BeginPushToTalk()` and `EndPushToTalk()` from your own input, for
  example an Enhanced Input action or a UMG button. A press shorter than 0.3 s
  sends nothing.
- **By code:** `StartListening(MaxDurationSeconds, EndOnSilenceSeconds, bSend)`
  starts recording. Listening ends with `StopListening()`, after
  `MaxDurationSeconds` (30 s at most), or after `EndOnSilenceSeconds` of
  silence that follows speech (0: off). `CancelListening()` discards the
  recording. Example: listen when the character stops speaking.

  ```cpp
  // In the header: UFUNCTION() void HandleSpeechEnd(const FString& StagingId, const FString& Text);
  NpcifyCharacter->OnSpeechEnd.AddDynamic(this, &AMyNpcCharacter::HandleSpeechEnd);

  void AMyNpcCharacter::HandleSpeechEnd(const FString& StagingId, const FString& Text)
  {
      NpcifyCharacter->StartListening(10.0f, 0.8f, true);
  }
  ```

- **Events:** `OnListeningStateChanged` gives `Idle`, `Starting`, `Listening`
  and `Recognizing`. `OnTranscript(Text, bSent)` gives the recognised text;
  `bSent` is true when it became the player's message. An empty text means
  that no speech was heard; nothing is sent. With `bSend` false, show the text
  first and send it with `SendTranscript(Text)`.
- **Input modes:** `InputModes` (Details panel, or `inputModes` in
  `ConfigureFromJson`) is a list of `Options`, `Text` and `Voice`; one mode
  forces it. Empty: every mode that the character permits. A baked
  conversation permits only `Options`, a character without custom replies
  permits only `Options`, and `Voice` needs the character's voice input;
  another configuration fails with `OnError` when the conversation starts. With `InputModes` set, `Speak` needs `Text`, `Reply`
  needs `Options` or `Text`, and listening needs `Voice`.
- **Language:** `SpeechLanguage` is an optional hint (`ja`, `zh`, `en`). Without
  it the server detects the language.
- **Microphone:** the SDK records the default input device with the engine's
  `AudioCapture` plugin, which the plugin descriptor enables. The SDK does not
  ask for the microphone permission: on Android add `RECORD_AUDIO` and ask for
  it at run time, and on iOS set the microphone usage description in the
  project settings.
- **Transport:** the audio streams on the conversation socket while the player
  speaks, from 0.3 s on. When the stream gives no text (no connection, a
  timeout, a refusal), the SDK sends the same recording as one WAV file to
  `POST /conversations/:id/speech`. The server charges each recognition to the
  character owner at the provider's price.

## Live Motion

When the owner of a character turns **Live motion** on, the server generates
the body motion of each reply and streams it as pose frames. The component plays them
on the skeletal mesh of the owner; for any other character it keeps the
prepared animation clips (`OnAnimationRequested`).

- **Mesh:** the first skeletal mesh of the owner, or `LiveMotionMesh`. The SDK
  needs the VRM humanoid bones: it reads the table that VRM4U stores with the
  imported mesh, or you set `LiveMotionBones` (VRM bone such as `hips` or
  `leftUpperArm` to skeleton bone). The reference pose must be the VRM T-pose.
- **Animation:** play idle and other animations as before (an Animation
  Blueprint, `PlayAnimation`, montages). After the animation of each frame the
  component sets the 22 bones of the live pose with FK (in over 0.3 s, out
  over 0.5 s); hair, fingers and attachments follow their parents.
- **Warm-up:** call `PrepareLiveMotion()` when the player shows that they will
  reply, for example when the reply box gets focus or the player opens the
  conversation with a talk key. Push-to-talk calls it at the press. It runs once
  per conversation and costs the character owner only when the character has
  live motion on.
- **Options:** `bLiveMotion` turns it off; `LiveMotionRootMode` `World` keeps
  the generated hips movement (default `Anchored`: the character stays where
  you put it).
- **State:** `IsLiveMotionReady()`, `GetLiveMotionWeight()`,
  `GetLiveMotionStats(StagingId, ...)` (frames received and played, the staging
  time of the first played frame), `OnLiveMotionFrames` and
  `GetHumanoidBoneName(VrmBone)`.
- **Transport** — Motion frames share the conversation socket with the
  player line and its streamed reply. A refusal stops reconnect attempts
  for the named conversation.

## Appearance Variants

A staging can change the character's appearance variant with a
`switch_variant` tool call.
Give each variant a skeletal mesh in `VariantMeshes` (variant key to mesh). At a
change the component sets that mesh on the primary skeletal mesh component
(`SetSkeletalMeshAsset`), binds live motion to it and broadcasts
`OnVariantChanged`.

A change of variant changes the model only. The motion continues on the next
mesh (SDK 0.8.1 and later):

- **Same skeleton:** the engine keeps the animation; the SDK changes nothing.
- **Other skeleton** (each VRM4U import has its own `USkeleton`): the engine
  makes a new anim instance. The SDK gives it the state of the previous one: a
  `PlayAnimation` animation continues with its asset, time, play rate and loop
  mode, and each active montage continues at its position and weight. The
  animation asset must play on the next skeleton (the same bones, or a
  compatible skeleton). Use `OnVariantChanged` to play the variant's own
  animations. The state of an Animation Blueprint (state machines, variables)
  starts again.
- **Live motion:** the weight and the pose continue on the next mesh.
- **Spring bones:** with another skeleton the engine also makes a new
  post-process anim instance, so the VRM4U spring bones start again from their
  rest shape. With the same skeleton they continue.

## Sight

When the owner of a character turns **sight** on in its Vision tab, the
character can see: the component sends frames of the game view on the
conversation stream, the server describes each frame with the owner's vision
provider, and the character reads the observations of the last 60 s in its
next reply. The owner pays each frame.

```cpp
Npc->OnSight.AddDynamic(this, &AMyGame::HandleSight); // const FNpcifySightObservation&
Npc->OnSightState.AddDynamic(this, &AMyGame::HandleSightState);
if (Npc->GetSightState() == ENpcifySightState::Off)
{
    Npc->StartSight(FNpcifySightOptions()); // the game viewport
}
```

- **State:** `GetSightState()` is `Unavailable` until the character info turns
  sight on (the component reads it when a conversation starts), and in a baked
  conversation; then `Off`, `Starting` or `On`. `OnSightState(State,
  ErrorCode)` reports each change; `ErrorCode` is the code that stopped sight
  or its start.
- **Source:** no source in `FNpcifySightOptions`: the game viewport, with the
  HUD (its back buffer, read in `OnBackBufferReadyToPresent`). `Texture`: a
  render target or another texture. `SceneCapture`: the render target of a scene
  capture, for example a capture at the character's eyes; a capture that does
  not render every frame renders the scene at each check, four times a second
  (use `SCS_FinalColorLDR`). These frames have the source `game`. With
  `bCameraSource` the texture is the player's camera (source `camera`), for
  example the `UMediaTexture` of a webcam media player of your game; the SDK
  does not open a webcam.
- **Colour:** a render target holds linear colour in every format (a canvas,
  and a scene capture also with `SCS_FinalColorLDR`, write linear values into
  `RTF_RGBA8` and `RTF_RGBA16f`), so the SDK gives its frames the gamma back.
  A scene capture into `RTF_RGBA8_SRGB` gives dark frames: use `RTF_RGBA8` or
  `RTF_RGBA16f`. A scene capture has no auto exposure of the main view, so its
  frames can be darker than the viewport. Another texture (a media texture) is
  copied as it is, unless it is an sRGB or a float texture. Set the console
  variable `npcify.Sight.SaveFolder` to a folder to keep each frame as a JPEG
  and see what the character sees.
- **Frames:** the render thread scales the picture to fit inside 640 x 360,
  and `FRHIGPUTextureReadback` copies it to the CPU without a flush of the game
  or render thread. On an Apple GPU the SDK reads the readback from shared
  memory after its fence (the Metal RHI of the engine waits for an idle GPU
  when it maps a readback); an Intel Mac takes that wait at each check.
  Worker threads make the 32 x 18 luma grid and the JPEG
  (`IImageWrapper`, quality 70, then 50 once above 200 KiB). Every 250 ms the
  SDK compares the grid with the last one: a mean change above
  `MotionThreshold` (8 on 0 to 255) sends a frame when one second passed since
  the last frame; else a frame goes every `IntervalMs` (5000, at least 1000).
  One frame waits for its acknowledgement at a time. No frames while the
  application is in the background or the game is paused.
- **Codes:** `SIGHT_DISABLED`, `INSUFFICIENT_POINTS`,
  `CONVERSATION_ACCESS_DENIED` and `SIGHT_SOURCE_ENDED` stop sight and go to
  `OnError` (`"CODE: message"`) and `OnSightState`. After `SIGHT_DISABLED` the
  state is `Unavailable` until the next conversation reads the character info
  again. Other codes, a timeout (20 s) and a lost connection skip the frame;
  after a lost connection the next frame joins the conversation again first.
  `StartSight` returns false and reports `OnError` for `SIGHT_DISABLED`,
  `CONVERSATION_REQUIRED` and `SIGHT_ALREADY_STARTED`; a start that fails later
  (`SIGHT_SOURCE_UNAVAILABLE`, `CAMERA_UNAVAILABLE`, a failed join) reports
  `OnSightState(Off, Code)` and `OnError`.
- **Events:** `OnSight` gets the observations of the current conversation
  (`Summary`, `People`, `Persons`, `Text`, `Model`, `CostPoints`). `StopSight`,
  `ResetConversation` and `EndPlay` stop sight. `LogNpcifySight` notes the size
  and the acknowledgement of each frame, and the costs of the source when sight
  stops.
- **Transport:** the frames go on the conversation stream as the binary
  Socket.IO event `conversations:sight`. The plugin needs the engine modules
  `ImageWrapper`, `RenderCore`, `RHI`, `Slate` and `SlateCore`.

## Spatial Voice

The voice is 3D by default (`bSpatialAudio`): it comes from the character, with
left/right panning and distance falloff. Unreal plays a sound without attenuation
settings in 2D, so the SDK gives the voice its own attenuation: linear falloff,
full volume within `VoiceInnerRadius` (250 cm), and silence `VoiceFalloffDistance`
(2750 cm) after that.

- Set `VoiceAttenuation` to use a `USoundAttenuation` asset of your game
  (for example with a binaural spatialization plugin, occlusion or reverb sends).
- An `UAudioComponent` that the owner actor already has keeps its own
  attenuation settings.
- Turn `bSpatialAudio` off for a 2D voice, for example in a menu or a phone call.
- After you change these properties at run time, call `ApplyVoiceSpatialization()`.

Unreal hears from the camera by default. In a third-person game, call
`APlayerController::SetAudioListenerAttenuationOverride` with the player character
so that the distance to the player sets the volume, while the camera direction
sets the panning.

## Blinks

The face blinks as people do, by the rules of the Web SDK and the rendered
video (`Npcify::FNpcifyIdleBlinks`):

- The interval between two blinks is irregular: 3.2 s in the middle, 1.2 s at
  least, 9 s at most (about 17 blinks a minute). While the character speaks
  (visemes play), the intervals are a quarter shorter.
- A blink takes 300 ms: the lids close in 80 ms, stay closed for 50 ms and open
  in 170 ms, fast at first and slowly at the end. One blink takes 0.85 to 1.25
  times that length. A second, shorter blink follows 12 % of the blinks.
- A blink goes with a movement. The component asks for one when an animation
  starts (`PlayAnimation` or a staging cue: 9 in 10), on the return to the idle
  animation (6 in 10), at the start of live motion (9 in 10), at a fast turn of
  `HeadBoneName` (none below 8 degrees, always from 30 degrees, measured against
  the direction of 0.3 s ago) and at a large gaze shift of `LookAt` (the same
  numbers).
- No movement starts a blink while one plays or within 0.6 s after one.
  Requests less than 0.5 s apart count as one movement with the largest
  chance.
- A cue on `blink`, `blinkLeft` or `blinkRight` stops the idle blink while it
  plays. The blink plays in full with every emotion: before 0.9.0 a `happy`
  weight above 0.5 made it smaller (a fifth at full `happy`), although on a
  generated face `happy` plays only the mouth smile.

A game that plays its own animations calls `NoteAnimationStarted(AnimationId)`
when it starts one, for example the return to idle at the end of a gesture.
The idle animation is the character's `idleAnimationId` ("idle" until the
character info is read). `RequestBlink(Chance)` asks for a blink at any other
movement. Turn `bAutoBlink` off to drive the lids yourself.

The SDK plays one morph target for each lid (`Npcify::FNpcifyMorphTargetPlan`).
A generated face has `blink`, `blinkLeft`, `blinkRight`, `eyeBlinkLeft` and
`eyeBlinkRight`, and a VRoid face has `Fcl_EYE_Close` and its two sides. Before
0.9.0 all of them played the blink, so each lid closed two or three times.

### Expressions of the VRM File

A mesh that VRM4U imported has the expressions of its VRM file (VRM4U's
`BlendShapeGroup` data). Since 0.10.0 the SDK reads them and plays each expression with the
morph targets that the file binds to it, as the Web SDK does. For a generated
face, `happy` plays the joy shape of the face and stops the blinks, and `ou`
and `oh` play only their own shapes.

- An expression that the file binds does not play by alias names. Thus a bound
  `happy` does not play `mouthSmileLeft`, and a bound `aa` does not play
  `jawOpen`.
- An expression without binds keeps the alias names. The gaze of a generated
  face is an example: its eyes are bones, so `lookLeft` plays `eyeLookOutLeft`
  and `eyeLookInRight`.
- "Is binary" and the overrides of the blinks and of the gaze apply.
- A file with `blinkLeft` and `blinkRight` but without `blink` plays a blink on
  the two sides.
- Only the preset expressions play. Custom expressions of the file have no
  weight in the mixer.
- VRM4U keeps no bind weight for a VRM 1.0 file: each bind plays in full.

A mesh without that data plays by the alias names of its morph targets.

## Example Project

[midaikidev/npcify-example-unreal](https://github.com/midaikidev/npcify-example-unreal)
is a third-person UE 5.8 game with a baked offline NPC and an online NPC. It
imports the VRM models with VRM4U and has an RPG dialogue UI in C++.
<!-- public:end -->

## Internal documents

For the maintainers of this repository (not on the website):

- [Actor Protocol](../../docs/actor-protocol.md)
- [Streaming reply](../../docs/streaming_reply.md#engine-sdks)
- [ADR 0018: player session availability](../../docs/adr/0018-player-session-availability.md)
- [Voice input](../../docs/voice-input.md)
- [Real-time motion](../../docs/realtime-motion.md)
- [Performance protocol](../../docs/performance-protocol.md)
- [Sight](../../docs/sight.md)
- [Template-face playback](../../packages/vrm-renderer/README.md#template-face-playback)

## Running Standalone C++ Tests

Run them from the repository root; they read fixtures from
`packages/ts-shared/compat`. The release runs the same script.

```bash
CXX=c++ bash clients/ue-client/scripts/run-unit-tests.sh
```
