# boards

One directory per board: the thin layer that gives [`core/`](../core/) a screen, storage, a network and a clock.

| Board | State |
|---|---|
| [`m5stack-cores3/`](m5stack-cores3/) | Development: pairs, asks for the company's name to be confirmed, shows the status |
| [`linux/`](linux/) | Development: runs on a Raspberry Pi 3's own screen as a service; pairs, asks for the company's name to be confirmed, shows the status |

[`common/`](common/) holds what every board shares: the texts of the screens, in every language.
[`common/lvgl/`](common/lvgl/) holds the screen layer every LVGL board shares: the screens and views, what a press means, LVGL's configuration and fix, and the fonts.
