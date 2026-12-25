# BR3DS relay

Lets consoles play online without anybody opening a port on their router. The host's 3DS runs the match. This server only gives the table a code, lets others in with it, lists the tables whose hosts want that, and passes packets between them. It knows nothing of the game and stores nothing.

There are two versions that do the same: `cloudflare/` for a free web host, and `relay.py` for a computer of your own.

## Free: Cloudflare Workers

You need a free [Cloudflare](https://dash.cloudflare.com/sign-up) account and [Node.js](https://nodejs.org). In this folder's `cloudflare`:

```sh
npx wrangler login
npx wrangler deploy
```

The first asks you to sign in with your browser. The second may ask you to pick a name for your `workers.dev` address, then prints it, such as `https://br3ds-relay.yourname.workers.dev`. Opened in a browser, it says "BR3DS relay". That is the server's address for the game.

The free plan stops at a daily limit (100,000 requests, counted as [Cloudflare's pricing page](https://developers.cloudflare.com/durable-objects/platform/pricing/) says) and goes on the next day. By estimate, a table of four sends 12 to 15 messages a second. That page counts 20 messages as one request, so the limit would be some 40 hours of play a day, for all tables together. This has not been measured on a live server.

Other free hosts mostly don't work: they only take encrypted connections, which the game can't make. Koyeb may, with the Dockerfile here; that is untested.

## On your own computer

It needs a computer the consoles can reach, with TCP port 29321 open. Either:

```sh
python3 relay.py            # Python 3.9 or later, nothing else to install
```

or, with Docker:

```sh
docker build -t br3ds-relay .
docker run -d --restart unless-stopped -p 29321:29321 br3ds-relay
```

| Option | Default | |
|---|---|---|
| `--port` | `$PORT`, or 29321 | |
| `--bind` | 0.0.0.0 | the network address to listen on |
| `--tables` | 500 | the most there can be at once |
| `--per-address` | 24 | connections from one internet address |
| `--proxied` | on if `$PORT` is set | a web host's proxy is in front: take each player's address from it. Leave it off otherwise, or anybody can claim any address |

## In the game

Everybody uses the same server: MULTIPLAYER, tick **ONLINE**, then **SERVER** and type its address (`br3ds-relay.yourname.workers.dev`, `play.example.org`, or `play.example.org:8000` for another port). The console remembers it.

- **With friends:** the host picks HOST TABLE and passes on the code; the others pick JOIN WITH CODE and type it.
- **With anybody:** the host picks HOST TABLE and unticks FRIENDS ONLY. The table then shows under SEARCH FOR LOBBIES, for everybody on the same server.

To have your own builds offer your server from the start, put its address in `local/relay.txt` (git-ignored), or use `make relay=<address>`.

## Good to know

- **Nothing is encrypted.** Nicknames and the match pass through readable to whoever runs the server or the networks between. No passwords or accounts exist.
- A public table shows the host's nickname to everybody on the server, and its host can't be checked: a modified console could see the shells.
- A table's code is six random letters and numbers. An address that tries 20 wrong codes in a minute has to wait.
- A table stays for a minute after its host's connection breaks, so the host can come back to it.
- Connections that say nothing, flood, or send something else are closed.
