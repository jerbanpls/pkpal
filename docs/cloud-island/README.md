# Cloud Islands on your own server (experimental)

The game's Cloud Islands need a server. PKPal has none: you or a friend runs one, for example
[Raikaru/pokopia-cloud-server](https://github.com/Raikaru/pokopia-cloud-server), and everyone types its address. Nothing contacts the game's
original servers: their names lead to the address you typed, or nowhere. Without an address the feature is off.

## Set it up

1. Start the server, and keep its certificate file (`ca.der`) at hand. Whoever runs it opens the ports its own guide names.
2. On a computer: open **Play together** in the launcher, then **Cloud Islands**, type the server's IPv4 address,
   choose the certificate file and switch it on. While the switch is off, the game says it cannot connect (error 2006).
   On Android: copy the file to `/sdcard/PKPal/cloud_ca.der`, then type the address in the app's **Settings**, **Home Cloud Islands server**.
3. Start the game. Each player needs a save of their own.

Everyone on the server needs the same game version. Players on one island also connect straight to each other, so you see each other's IP
addresses. The island file travels unencrypted by default: use a server run by someone you trust. [PRIVACY.md](../../PRIVACY.md) has the details.

Mods and cheats do not have to match. Those that change the world pause while others are on the island with you: [Mods](../mods.md#link-play-and-cloud-islands).

## The keys in `pkp.ini`

```ini
[net]
cloud_server = 192.0.2.10         ; the server's IPv4 address; empty: off
cloud_ca = /path/to/ca.der        ; the server's CA certificate, DER (none is built in)
cloud_storage_port = 8080         ; the server's plain HTTP port for the island file (its --http-port); 0: through the gateway below
cloud_gateway_port = 18443        ; local port of that gateway (0 = off)
```

With `cloud_storage_port = 0`, run `gateway.py --server <address>:443 --ca <ca.crt> --sni storage.npln.nintendo.net` next to the game: the island
file then goes through it, encrypted. The game encrypts everything else itself.

## Limits

- Go to an island one after another: wait until the first player stands on it, then the next one opens the destination page. The game looks
  for other players when that page opens. If two players open it before either has arrived, each gets a room alone, and only the last
  saved island stays. If that happened, one of you goes home and visits again.
- Not on phones and computers behind strict routers: there is no relay for Cloud Islands.
- "Send a report" in the game does nothing useful: no server answers it.
- Two copies of one save are the same player, and the host refuses its own number (error 9005). `save_uuid.py <save dir> reroll` gives a copy
  a new player number. Make a copy of the save first.
