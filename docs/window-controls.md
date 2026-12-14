# Window control placement

Window headers place their control group on the left by default. Applications
can read or change the shared preference with
`cutefish::ui::window_controls::onRight()` and
`cutefish::ui::window_controls::setOnRight(bool)`. The setter stores the
choice in the user's Cutefish configuration and updates open Toolkit windows.

The preference is shared with the Cutefish compositor and appearance service
at `~/.config/cutefish/window-controls.conf`. Its contents are `left` or
`right`, followed by a newline. A missing or unrecognized value uses the
original left placement. The appearance service uses the same value to update
GTK3 and GNOME window-manager button layouts.

Headers reserve space from the measured visible button group, using logical
window coordinates. Their content can query the leading and trailing insets
from `WindowHeader`; the values follow the selected side and account for
button spacing and the current style. This lets header controls remain clear
of window buttons without a fixed pixel offset.
