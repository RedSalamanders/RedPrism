- Follow Windows' animation setting (Settings > Accessibility > Visual effects > Animation effects) in every chrome
  palette, high contrast included. Both palettes forced motion on, so the chrome animated for a user who had turned
  animations off. The change applies at once when the setting changes. The marching ants of a selection still move.
  - Validation: the self-test checks every palette with motion on and off, the live refresh on `WM_SETTINGCHANGE`, and
    that the busy indicator asks for no frame with animations off.
