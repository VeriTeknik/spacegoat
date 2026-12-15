# Model quotas as cards (Maylo feed)

`sg_quota_cards.py` reads the quota feed of [Maylo Quota Dial](https://github.com/ugurozer84/maylo-quota-dial) and shows it on a SpaceGoat display device as cards ([`spec/device.md`](../../spec/device.md), sections 9 and 10.6).
It takes no code from Maylo, only the shape of its feed (`GET /v1/quota`, version 1, [`docs/protocol.md`](https://github.com/ugurozer84/maylo-quota-dial/blob/main/docs/protocol.md)).
Python 3.10 or later, standard library only.

## What it shows

| Card id | When | What |
|---|---|---|
| `quota-gemini`, `quota-claude`, `quota-openai` | the provider has at least one known window | a ring filled with the part used of its first known window, the sentence `*38%* of 5H used`, the time to reset, and each known window's part left as a figure |
| `quota-server` | the feed has `server` and its `updatedAt` is within 10 minutes | the status as the sentence, CPU, RAM and disk as bodies (a horizon when the feed has none of them), the uptime as a figure, and a note when the site does not answer |

- A window the feed does not know (`{}`, or a value outside the feed's rules) is never shown as 0. A provider with no known window, and a server reading older than 10 minutes, is cleared.
- `demo: true` in the feed is said on every card ("Demo data.").
- Every card lives 120 seconds (`--ttl`) and is sent again every 30 (`--interval`); `--ttl` must be at least `--interval` + 30: one read and send is cut off at 30 seconds (10 for the feed), however slowly an answer comes in, and the cards it could not renew run out on their own. If this program stops, or the feed cannot be read, nothing is sent and the cards leave the screen when their time runs out: an old number never stays on.
- The words follow the display's language. On the display's own machine they follow its `lang` line in `/etc/spacegoat/display.conf`, read as the display reads it. Sending to another device, they are Turkish, the device's own default. `--lang en|tr` sets them. The window names (`5H`, `WEEK`) are the feed's.
- A card shows only in its turn, only while the device's level is calm or a decision is pending, and, when the device has a `views` line, only if that line names it; with none, every live card takes its turn (`spec/device.md` 10.5).

## Running it

Put the feed's bearer token in a file only you can read:

```
install -m 600 /dev/null ~/.config/maylo.token && $EDITOR ~/.config/maylo.token
```

On the display device itself (a Linux display), as a member of `spacegoat-cards`:

```
python3 -I sg_quota_cards.py --feed http://192.168.1.10:8787/v1/quota --token-file ~/.config/maylo.token
```

To another device on the same network, through its network door (opened at the device, `boards/linux/README.md`, "Cards from another machine"):

```
python3 -I sg_quota_cards.py --feed http://192.168.1.10:8787/v1/quota --token-file ~/.config/maylo.token \
        --to 192.168.1.50 --sender k3m9x2pa --secret-file ~/.config/sg-card.secret
```

With no `views` line on the display the cards take their turns as they are. If it has one, name them in it, for example `views = status quota-claude quota-gemini quota-server`.

`--once` reads and sends once and exits: 0 when every card was taken, 1 when the feed could not be read or a card was not taken, 2 when the card service cannot be reached, 64 when it was not started as it should be.

## What it does not do

- Of the device it reads only the `lang` line of its configuration, and only on the same machine with `--lang auto`. It reads nothing of the company or the status, and sends nothing to the hub service.
- It never logs the token, the secret or a card's text; a failure is one line on stderr that names what failed.
- It does not draw anything itself: how a ring or bodies look is the device's.

## Tests

From the repository root:

```
python3 -I -m unittest discover -v -s contrib/maylo-quota-cards/tests
```

They check the feed-to-card vectors (`tests/vectors.json`), that every card it can make is one a device takes (against `spec/vectors/card-views.json`), the signatures against `spec/vectors/card-signing.json`, and both ways of sending against stand-ins.
