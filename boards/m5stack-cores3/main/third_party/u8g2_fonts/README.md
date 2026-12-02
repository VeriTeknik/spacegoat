# Screen fonts

Two bitmap fonts from [u8g2](https://github.com/olikraus/u8g2): Helvetica 14 px regular and 25 px bold, the `_te` builds that hold Unicode 32-701.

They are here because none of the fonts built into the display library has every Turkish letter (ğ, ı, İ are missing from all of them), and a screen that drops letters is not readable.

| | |
|---|---|
| Source | `csrc/u8g2_fonts.c` at u8g2 commit `414efcdb7a908667ea461c9e3a3a31da14fc4ea5` (tag 2.37.1) |
| SHA-256 of that file | `9d9e7008243cb2e9706176540c5b7d4850d75dd972a54a71a9993e1ae4a1903e` |
| Arrays taken | `u8g2_font_helvR10_te`, `u8g2_font_helvB18_te` |
| Change | array names only (`sg_font_...`); the bytes are the upstream bytes |
| Licence | `LICENCE.txt` (the X11 font notice from the u8g2 `LICENSE` file) |

To reproduce `sg_fonts.c`, download the source file, check its digest, and run in its directory:

```sh
python3 extract.py u8g2_font_helvR10_te u8g2_font_helvB18_te
```

The output is the body of `sg_fonts.c` after its first three lines; `SHA256SUMS` holds the digest of the committed file.
