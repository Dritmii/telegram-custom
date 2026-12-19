#pragma once

class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace AyuArchive {

// Search in the personal server archive, set up in tdata/archive.json.
[[nodiscard]] bool Available(not_null<Main::Session*> session);
void ShowSearch(
	not_null<Window::SessionController*> controller,
	PeerData *peer = nullptr);

} // namespace AyuArchive
