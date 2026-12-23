#include <huxerui/huxerui.h>
#include <huxerui/media_player.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <optional>

#include "voice_effects.h"

using namespace huxerui;
using namespace std::chrono_literals;

namespace {

using voice_studio::VoicePreset;

const auto background = Color::Rgb(10, 15, 23);
const auto surface = Color::Rgb(19, 27, 39);
const auto control = Color::Rgb(27, 39, 54);
const auto outline = Color::Rgb(45, 60, 77);
const auto foreground = Color::Rgb(237, 245, 252);
const auto secondary = Color::Rgb(159, 179, 199);
const auto accent = Color::Rgb(107, 234, 204);
const auto recording_color = Color::Rgb(255, 129, 151);
const auto paused_color = Color::Rgb(253, 200, 125);

struct PresetInfo {
  VoicePreset preset;
  const char* name;
  const char* description;
};

constexpr std::array presets{
    PresetInfo{VoicePreset::Original, "Original", "Unprocessed microphone audio."},
    PresetInfo{VoicePreset::Deep, "Deep", "Lower pitch and formants for a fuller voice."},
    PresetInfo{VoicePreset::Chipmunk, "Chipmunk", "Higher pitch and formants for a bright, cartoon voice."},
    PresetInfo{VoicePreset::Robot, "Robot", "Ring modulation adds a metallic buzz."},
    PresetInfo{VoicePreset::Radio, "Radio", "Narrow-band filtering and soft clipping simulate a walkie-talkie."},
    PresetInfo{VoicePreset::SlowMotion, "Slow Motion", "0.8x speed with pitch preserved. The take is 25% longer."},
};

struct Take {
  File file;
  VoicePreset preset;
  media::AudioFormat format;
  media::MediaTimestamp duration;

  bool operator==(const Take&) const = default;
};

struct Meter {
  std::array<float, 64> history{};
  std::size_t next = 0;
  std::optional<audio::AudioInputLevel::Channel> level;

  bool operator==(const Meter&) const = default;
};

Text Label(StringVariant text, float size = 14.0F, Color color = foreground,
           FontWeight weight = FontWeight::Regular) {
  return Text(std::move(text)).Style({Font::System(size).WithWeight(weight), color});
}

Text MonoLabel(StringVariant text, float size, Color color = secondary) {
  return Text(std::move(text)).Style({Font::Monospace(size), color});
}

std::string ClockLabel(double seconds) {
  const auto tenths = static_cast<long long>(std::max(0.0, seconds) * 10.0);
  std::array<char, 32> label{};
  std::snprintf(label.data(), label.size(), "%02lld:%02lld.%lld", tenths / 600, tenths / 10 % 60, tenths % 10);
  return label.data();
}

std::string FormatLabel(const media::AudioFormat& format) {
  std::array<char, 32> label{};
  std::snprintf(label.data(), label.size(), "%g kHz / %s", format.sample_rate / 1000.0,
                format.ChannelCount() == 1 ? "Mono" : "Stereo");
  return label.data();
}

float Dbfs(float level) { return 20.0F * std::log10(level); }

std::string LevelLabel(float level) {
  if (!(level > 0.0F)) return "-inf dBFS";
  std::array<char, 32> label{};
  std::snprintf(label.data(), label.size(), "%.1f dBFS", Dbfs(level));
  return label.data();
}

ThemeSpec StudioColors() {
  auto spec = HuxerDarkThemeSpec();
  spec.colors.primary = accent;
  spec.colors.on_primary = background;
  spec.colors.primary_container = Color::Rgb(25, 60, 59);
  spec.colors.on_primary_container = accent;
  spec.colors.background = background;
  spec.colors.surface = surface;
  spec.colors.surface_container = surface;
  spec.colors.surface_container_high = control;
  spec.colors.on_surface = foreground;
  spec.colors.on_surface_variant = secondary;
  spec.colors.outline = outline;
  return spec;
}

ButtonStyle ActionStyle(bool primary) {
  ButtonStyle style;
  style.normal.background = primary ? accent : control;
  style.normal.corner_radii = CornerRadii{11.0F};
  style.disabled.background = Color::Rgb(24, 33, 46);
  style.disabled.foreground = Color::Rgb(107, 126, 145);
  style.label_style = {Font::System(14.0F).WithWeight(FontWeight::SemiBold), primary ? background : foreground};
  style.minimum_height = 48.0F;
  return style;
}

ThemeDefinition StudioControls() {
  ThemeDefinition theme;
  theme.Set(ActionStyle(true));
  ChipStyle chip;
  chip.normal.background = control;
  chip.normal.border = Border{outline};
  chip.normal.corner_radii = CornerRadii{11.0F};
  chip.selected.background = Color::Rgb(25, 58, 57);
  chip.selected.foreground = accent;
  chip.selected.border = Border{accent};
  chip.disabled.background = surface;
  chip.disabled.foreground = secondary;
  chip.disabled.border = Border{outline};
  chip.disabled_selected.background = Color::Rgb(25, 53, 53);
  chip.disabled_selected.foreground = accent;
  chip.disabled_selected.border = Border{Color::Rgb(70, 144, 134)};
  chip.label_style = {Font::System(14.0F).WithWeight(FontWeight::SemiBold), foreground};
  chip.minimum_height = 54.0F;
  theme.Set(chip);

  SliderStyle slider;
  slider.active_track = accent;
  slider.thumb = accent;
  slider.inactive_track = outline;
  slider.height = 36.0F;
  theme.Set(slider);
  return theme;
}

View SecondaryAction(View action) {
  ThemeDefinition theme;
  theme.Set(ActionStyle(false));
  return Theme(theme, std::move(action));
}

View Panel(View content) {
  return std::move(content).With(Padding{20.0F}, Background{surface}, Border{outline}, CornerRadius(18.0F));
}

const File& RecordingDirectory(const ApplicationHandle& app) {
#ifdef __EMSCRIPTEN__
  return app.Directories().temporary_directory;
#else
  return app.Directories().data_directory;
#endif
}

#if defined(__EMSCRIPTEN__) || (defined(__linux__) && !defined(__ANDROID__))
void StartRecording(ApplicationHandle, TaskScope, State<bool>, State<bool> record_requested, State<std::string>) {
  record_requested = true;
}
#else
void StartRecording(ApplicationHandle app, TaskScope tasks, State<bool> authorizing,
                    State<bool> record_requested, State<std::string> error) {
  authorizing = true;
  tasks.Launch([app, authorizing, record_requested, error]() -> Task<void> {
    auto permission = co_await app.CheckPermissionAsync(Permission::Microphone);
    if (permission != PermissionStatus::Granted)
      permission = co_await app.RequestPermissionAsync(Permission::Microphone);
    authorizing = false;
    if (permission == PermissionStatus::Granted) {
      record_requested = true;
    } else {
      error = "Microphone access is required to record.";
    }
  });
}
#endif

View LevelGraph(const Meter& meter, bool wide) {
  return Canvas([meter](PaintContext& paint, Size size) {
    constexpr float inset = 14.0F;
    const float width = size.width - 2 * inset;
    const float height = size.height - 2 * inset;
    if (width <= 0.0F || height <= 0.0F) return;
    for (const float fraction : {0.1F, 0.3F, 0.5F, 0.7F, 0.9F}) {
      const auto y = inset + fraction * height;
      paint.DrawLine({inset, y}, {size.width - inset, y}, outline, StrokeStyle{.width = 1.0F});
    }

    const auto step = width / meter.history.size();
    for (std::size_t index = 0; index < meter.history.size(); ++index) {
      const auto level = meter.history[(meter.next + index) % meter.history.size()];
      const auto bar_height = std::max(2.0F, level * height);
      const auto age = static_cast<float>(meter.history.size() - 1 - index) / (meter.history.size() - 1);
      const Color color{accent.red, std::lerp(accent.green, 0.54F, age),
                        std::lerp(accent.blue, 1.0F, age), level > 0.0F ? 1.0F : 0.4F};
      paint.DrawRect({inset + step * index, (size.height - bar_height) / 2.0F,
                      step * 0.7F, bar_height}, color, CornerRadii{3.0F});
    }
  }).With(Frame{.height = wide ? 168.0F : 124.0F}, Background{background}, CornerRadius(12.0F));
}

[[huxerui::composable]]
View InputMonitor(audio::AudioCaptureSession session, bool live, bool wide, State<double> elapsed) {
  const auto tasks = UseTaskScope();
  auto meter = UseState(Meter{});
  Lifecycle([tasks, session, live, meter]() -> std::function<void()> {
    if (!live) return [] {};
    meter = Meter{};
    const auto sampling = tasks.Launch([session, meter]() -> Task<void> {
      Meter next;
      for (;;) {
        if (const auto input = session.InputLevel()) {
          audio::AudioInputLevel::Channel level;
          for (std::uint32_t channel = 0; channel < input->channel_count; ++channel) {
            level.rms = std::max(level.rms, input->channels[channel].rms);
            level.peak = std::max(level.peak, input->channels[channel].peak);
          }
          next.level = level;
          next.history[next.next] = level.rms > 0.0F
              ? std::clamp((Dbfs(level.rms) + 60.0F) / 60.0F, 0.0F, 1.0F)
              : 0.0F;
          next.next = (next.next + 1) % next.history.size();
          meter = next;
        }
        co_await Delay(50ms);
      }
    });
    return [sampling] { sampling.Cancel(); };
  }, live);

  const Meter snapshot = meter;
  const auto rms = live && snapshot.level ? LevelLabel(snapshot.level->rms) : "-- dBFS";
  const auto peak = live && snapshot.level ? LevelLabel(snapshot.level->peak) : "-- dBFS";
  return Column {
    Row {
      MonoLabel(ClockLabel(elapsed), wide ? 40.0F : 32.0F, foreground),
      Spacer(),
      Column {
        MonoLabel("RMS " + rms, 13.0F, accent),
        MonoLabel("Peak " + peak, 13.0F, secondary),
      }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::End)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center)),
    LevelGraph(snapshot, wide),
  }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

View EffectPicker(State<VoicePreset> selected, bool busy, bool wide) {
  const VoicePreset current = selected;
  const auto card = [selected, current, busy, wide](std::size_t index) {
    const auto preset = presets[index];
    return Chip(preset.name, current == preset.preset)
        .OnChanged([selected, preset](bool) { selected = preset.preset; })
        .With(Grow(), Frame{.min_height = wide ? 68.0F : 54.0F}, Enabled(!busy));
  };
  return Panel(Column {
    Label("Voice effects", 19.0F, foreground, FontWeight::SemiBold),
    Row { card(0), card(1) }.With(Spacing(10.0F)),
    Row { card(2), card(3) }.With(Spacing(10.0F)),
    Row { card(4), card(5) }.With(Spacing(10.0F)),
    Label(presets[static_cast<std::size_t>(current)].description, 14.0F, secondary).With(Frame{.min_height = 36.0F}),
  }.With(Spacing(wide ? 16.0F : 12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

[[huxerui::composable]]
View LatestTake(Take take, media::MediaPlayer player, bool busy, bool wide) {
  const auto tasks = UseTaskScope();
  const auto picker = UseService<FilePicker>();
  auto saving = UseState(false);
  auto notice = UseState(std::string{});
  auto scrub = UseState(std::optional<float>{});
  auto progress = UseState(media::MediaPlaybackProgress{});
  const auto state = player.Status();
  player.OnProgress([progress](const media::MediaPlaybackProgress& value) { progress = value; });
  player.OnError([notice](const media::MediaError& error) { notice = error.message; });
  const auto duration = static_cast<double>(take.duration.ticks) / take.duration.timescale;
  const auto position = scrub->value_or(static_cast<float>(progress->position.count()));
  const auto play = state.play_when_ready;
  const auto loading = state.phase == media::MediaPlaybackPhase::Preparing;
  const auto can_seek = state.seekability == media::MediaSeekability::Seekable;
  const bool exporting = saving;
  const std::string& notice_text = notice;

  View slider = Slider(std::clamp(position, 0.0F, static_cast<float>(duration))).Range(0.0F, static_cast<float>(duration))
      .OnChanged([scrub](float value) { scrub = value; })
      .OnCommitted([player, scrub](float value) {
        scrub = std::nullopt;
        player.SeekTo(media::MediaTime{value});
      })
      .OnCanceled([scrub] { scrub = std::nullopt; })
      .With(Enabled(!busy && can_seek), Semantics{.label = "Playback position"});
  View actions = Row {
    Button(loading ? "Loading" : play ? "Pause playback" : "Play").OnClick([player, take, notice, play] {
      notice = std::string{};
      if (play) {
        player.Pause();
      } else {
        const auto phase = player.Status().phase;
        if (phase == media::MediaPlaybackPhase::Empty || phase == media::MediaPlaybackPhase::Failed) {
          player.Prepare(media::MediaSource(take.file));
        }
        if (!player.Play()) notice = "Playback is unavailable.";
      }
    }).With(Frame{.min_width = wide ? 146.0F : 0.0F}, Enabled(!busy && !loading)),
    SecondaryAction(Button(exporting ? "Exporting" : "Export WAVE").OnClick([tasks, picker, take, saving, notice] {
      saving = true;
      notice = std::string{};
      tasks.Launch([picker, file = take.file, saving, notice]() -> Task<void> {
        const SaveFileOptions options{
            .suggested_name = file.Name(),
            .filter = {.name = "WAVE audio", .extensions = {"wav"}, .content_types = {"audio/wav"}},
        };
        const auto result = co_await picker->SaveFileAsync(file, options);
        saving = false;
        notice = result.saved ? "WAVE exported." : "Export canceled.";
      });
    }).With(Enabled(picker && picker->CanSaveFiles() && !exporting))),
  }.With(Spacing(10.0F));
  View current_time = MonoLabel(ClockLabel(position), 12.0F);
  View end_time = MonoLabel(ClockLabel(duration), 12.0F);
  View transport;
  if (wide) {
    transport = Row { actions, current_time, std::move(slider).With(Grow()), end_time }
        .With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    transport = Column { slider, Row { current_time, Spacer(), end_time }, actions }
        .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }
  const View format = Label("WAVE / " + FormatLabel(take.format), 13.0F, secondary);
  return Panel(Column {
    Row {
      Label("Latest take", 19.0F, foreground, FontWeight::SemiBold),
      Label(presets[static_cast<std::size_t>(take.preset)].name, 13.0F, accent, FontWeight::SemiBold),
      Spacer(),
      wide ? format : View{},
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center)),
    wide ? View{} : format,
    transport,
    notice_text.empty() ? View{} : Label(notice_text, 13.0F, secondary),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

[[huxerui::composable]]
View VoiceStudio() {
  const auto app = UseApplication();
  const auto tasks = UseTaskScope();
  const auto player = media::UseMediaPlayer();
  const bool wide = UseViewportClass() == ViewportClass::Expanded;
  auto preset = UseState(VoicePreset::Original);
  auto record_requested = UseState(false);
  auto authorizing = UseState(false);
  auto recording = UseState(false);
  auto elapsed = UseState(0.0);
  auto latest = UseState(std::optional<Take>{});
  auto error = UseState(std::string{});
  const VoicePreset selected = preset;
  const bool wants_recording = record_requested;
  const auto session = audio::UseAudioCapture({
      .active = wants_recording || recording,
      .monitor_input_level = true,
      .pcm_processor = voice_studio::ProcessorForPreset(selected),
  });
  const auto status = session.Status();
  const bool live = status.state == audio::SessionState::Running;
  const bool paused = status.recording_paused;
  const bool finishing = !wants_recording && (recording || live || status.state == audio::SessionState::Stopping);
  const bool busy = authorizing || wants_recording || finishing;
  const bool can_pause = wants_recording && live && recording;
  const bool ticking = can_pause && !paused;

  Lifecycle([session, status, wants_recording, selected, app, tasks, player, record_requested, recording, latest, error] {
    if (wants_recording && !recording) {
      if (status.error) {
        error = status.error->message;
        record_requested = false;
      } else if (status.state == audio::SessionState::Starting || status.state == audio::SessionState::Running) {
        const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
        auto file = RecordingDirectory(app).Child("voice-" + std::to_string(stamp) + ".wav");
        recording = true;
        tasks.Launch([session, file, selected, player, record_requested, recording, latest, error]() -> Task<void> {
          if (!record_requested) {
            recording = false;
            co_return;
          }
          auto result = co_await session.RecordAsync(file, media::CodecId::PcmS16Le, media::ContainerFormat::Wave);
          record_requested = false;
          recording = false;
          if (result.Succeeded()) {
            const auto& summary = result.Value();
            latest = Take{file, selected, summary.format, summary.duration};
            player.Prepare(media::MediaSource(file));
          } else {
            error = result.Error().message;
          }
        });
      }
    }
  }, wants_recording, status);

  Lifecycle([tasks, elapsed, busy, ticking]() -> std::function<void()> {
    if (!busy) elapsed = 0.0;
    if (!ticking) return [] {};
    const auto start = std::chrono::steady_clock::now();
    const double previous = elapsed;
    const auto update = [elapsed, start, previous] {
      elapsed = previous + std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    const auto timer = tasks.Launch([update]() -> Task<void> {
      for (;;) {
        co_await Delay(100ms);
        update();
      }
    });
    return [timer, update] {
      timer.Cancel();
      update();
    };
  }, busy, ticking);

  const auto status_text = authorizing ? "Requesting" : finishing ? "Finishing" : paused ? "Paused"
      : ticking ? "Recording" : status.state == audio::SessionState::Suspended ? "Suspended"
      : wants_recording ? "Starting" : "Ready";
  const std::string& error_text = error;
  const auto status_color = paused ? paused_color : ticking ? recording_color : accent;
  auto input = Panel(Column {
    Row {
      Label("Input monitor", 19.0F, foreground, FontWeight::SemiBold),
      Spacer(),
      status.format ? Label(FormatLabel(*status.format), 12.0F, secondary) : View{},
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    InputMonitor(session, live, wide, elapsed),
    Row {
      Button(can_pause ? paused ? "Resume recording" : "Pause recording" : "Record")
          .OnClick([app, tasks, player, session, authorizing, record_requested, error, can_pause] {
            if (can_pause) {
              if (session.Status().recording_paused) session.ResumeRecording();
              else session.PauseRecording();
            } else {
              player.Pause();
              error = std::string{};
              StartRecording(app, tasks, authorizing, record_requested, error);
            }
          }).With(Grow(), Enabled(!busy || can_pause)),
      SecondaryAction(Button("Stop").OnClick([session, record_requested] {
        record_requested = false;
        session.StopRecording();
      })
          .With(Enabled(wants_recording))),
    }.With(Spacing(10.0F)),
    error_text.empty() ? View{} : Label(error_text, 13.0F, recording_color),
  }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)));

  auto effects = EffectPicker(preset, busy, wide);
  View workspace;
  if (wide) {
    workspace = Row { std::move(input).With(Grow(1.55F)), std::move(effects).With(Grow()) }
        .With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    workspace = Column { std::move(input), std::move(effects) }
        .With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }
  const std::optional<Take> take = latest;
  return ScrollView(Stack {
    Column {
      Row {
        Canvas([](PaintContext& paint, Size size) {
          float x = 0.0F;
          for (const float height : {10.0F, 21.0F, 32.0F, 17.0F, 10.0F}) {
            paint.DrawRect({x, (size.height - height) / 2.0F, 4.0F, height}, accent, CornerRadii{2.0F});
            x += 7.0F;
          }
        }).With(Frame{.width = 32.0F, .height = 32.0F}),
        Label("Voice Studio", wide ? 28.0F : 22.0F, foreground, FontWeight::Bold),
        Spacer(),
        Row {
          Canvas([status_color](PaintContext& paint, Size) {
            paint.DrawCircle({4.0F, 4.0F}, 4.0F, status_color);
          }).With(Frame{.width = 8.0F, .height = 8.0F}),
          Label(status_text, 13.0F, status_color, FontWeight::SemiBold),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Padding(EdgeInsets::Symmetric(12.0F, 6.0F)),
               Background(control), CornerRadius(16.0F)),
      }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center)),
      std::move(workspace),
      take ? LatestTake(*take, player, busy, wide).Key(take->file.Name()) : View{},
    }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch), Frame{.max_width = 1180.0F},
           Padding{wide ? 26.0F : 16.0F}),
  }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Start)))
      .With(Background{background}, ScrollBar());
}

} // namespace

View App() {
  return HuxerTheme(StudioColors(), Theme(StudioControls(), VoiceStudio()));
}

const Application application{
    App,
    {
        .window = {
            .title = "Voice Studio",
            .initial_size = {1024.0F, 624.0F},
            .minimum_size = Size{360.0F, 520.0F},
        },
        .show_debug_overlay = false,
        .application_hooks = {audio::Install, media::Install},
    }
};
