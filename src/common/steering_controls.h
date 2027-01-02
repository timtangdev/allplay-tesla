#pragma once

#include "phone_state.h"

class QObject;

namespace allplay {

enum class WheelAction { Previous, Next, PlayPause, Voice, PhoneAccept, PhoneEnd };
// Idle preserves the last player for resume, but returns track keys to QtCar.
enum class MediaSource { Idle, CarPlay, QtCar, Starting };
enum class NativePlayback { Unknown, Stopped, Playing };
using WheelSend = bool (*)(void *, WheelAction, bool down);

// Call on QtCar's GUI thread. The parent owns the returned controller.
QObject *installSteeringControls(QObject *parent, WheelSend send, void *opaque);
void setSteeringConnected(QObject *controls, bool connected, bool promptPlaying = false,
                          PhoneState phone = PhoneState::None, MediaSource source = MediaSource::CarPlay);
NativePlayback sampleNativePlayback(QObject *controls, NativePlayback observed);
bool canPauseNativeMusic(QObject *controls);

} // namespace allplay
