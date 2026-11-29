# Lomiri patch: phone + streamed desktop

Stock Lomiri 0.5.0 on a phone with two screens turns screen index 0 into a
virtual touchpad and runs a desktop shell on index 1, and a pointer device
flips the global `usage-mode` setting to Windowed for every screen. The order
of the Mir virtual output in the Screens model is not stable, so the roles
swapped between runs and the phone UI was lost.

With the patch, on a phone/tablet with more than one screen:

- the device panel (`outputTypeName` Internal/LVDS/DSI/eDP) keeps the normal
  phone shell, stays the primary screen (full greeter, fingerprint), keeps its
  OSK and never touches the global usage mode;
- a Mir virtual output (`outputTypeName` "Virtual", created by deskstream)
  always gets a desktop shell, and its greeter is the never-shown
  ShimGreeter (Shell.qml): the phone's lock must neither cover nor suspend
  the remote desktop. deskstream authenticates the browser with the phone's
  PIN and only keeps the virtual output while such a client is connected.

`orig/` holds ShellScreen.qml, OrientedShell.qml and Shell.qml from lomiri 0.5.0+0~20260910085057.5+ubports24.04.2,
`new/` the patched ones (also installed through the device overlay at
`oneplus-instantnoodle/overlay/system/usr/share/lomiri/`). The overlay copies
must be refreshed when the lomiri package changes.
