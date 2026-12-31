# New Card

Make a card with Leaf 1.0 in the second slot of your Miniloong Pocket 1, without
a computer. New Card erases the card you put there, sets it up, and copies your
games and saves to it. Then you swap the cards. Your old card keeps everything it
has, so you can always go back to it.

New Card is for a device that still runs the system it came with. Once yours runs
Leaf 1.0, you don't need it.

## Make your card

You need:

- A card of 16 GB or more. Everything on it gets erased.
- Your charger.
- Wi-Fi. New Card downloads Leaf 1.0, which is about 410 MB, and puts it on the
  card you use now until your new card is finished. You can also
  [copy it there yourself](#without-wi-fi).

1. Put the new card in the second slot and connect the charger.
2. Open **New Card** in **Apps** and press **A**.
3. Press **A** to download Leaf 1.0.
4. Check **Card** and **On It Now**, so you know you're erasing the right one.
5. Choose what happens to your **Games and Saves**. **Copy to New Card** puts
   them on the new card. **Keep on Old Card** leaves the new card without games,
   and your old card goes in the second slot.
6. Press **A**, then hold **A** until the bar is full.
7. When your new card is ready, choose **Turn Off** and take both cards out. Put
   the new card in the main slot.

## Without Wi-Fi

Download these two files on a computer:

- [xylem-mlp1-0.3.img.xz](https://github.com/Utility-Muffin-Research-Kitchen/xylem/releases/download/v0.3/xylem-mlp1-0.3.img.xz)
- [Leaf-1.0.0-xylem-mlp1.zip](https://github.com/Utility-Muffin-Research-Kitchen/Leaf/releases/download/v1.0.0/Leaf-1.0.0-xylem-mlp1.zip)

Copy them to the top of the card you use now, beside your `Roms` folder. Leave
them as they are, without unpacking them. New Card finds them there and skips the
download. When your new card is finished, you can delete them.

## Before you start: save inside your games

Save states of DS, Dreamcast and Saturn games don't work in Leaf 1.0. Saves you
make inside a game do. If you only have a save state, load it on your old card and
save in the game first. New Card reminds you when you have such save states.

## What gets copied

`Roms`, `Images`, `BIOS`, `Saves`, `States`, `Cheats`, `Themes`, `Music`,
`Videos`, `Screenshots` and `Recordings`. New Card reads every file back from
the new card and compares it with the original.

Some saves also get a copy where Leaf 1.0 looks for them:

| Saves | What New Card does |
| --- | --- |
| PSP | Copies your saves and save states |
| PICO-8 | Copies everything but `config.txt`, which holds paths of the old system |
| DS | Copies DraStic's saves to `Saves/NDS` |
| Dreamcast | Copies your VMUs from `Saves/Flycast` or `BIOS/dc` to `BIOS/dc/flycastrophe`. If a VMU is in both, the newest one with saves in it goes |
| Saturn | Puts the saves of both YabaSanshiro emulators together in `Saves/YabaSanshiro/backup.bin`. If both have a save of the same game, the newest stays |
| Nintendo 64 | Copies Mupen64Plus Next's saves to `Saves/arqN64` |
| Files right in `Saves` or `States` | Copies them to the folder of the emulator they belong to |

A save that's already in the new place stays as it is, except in the Saturn's file.

With **Keep on Old Card**, only the PSP and PICO-8 saves go to the new card, with
PICO-8's own files from `BIOS/PICO8`. The others get their copy on your old card, because that's where Leaf 1.0 looks for
the saves of games on it. DraStic's saves don't need one there: DSperate finds
them by itself. Nothing gets removed from your old card. If your old card already had
a `Saves/YabaSanshiro/backup.bin`, it stays beside the new one as
`backup-0.14.bin`.

## What doesn't get copied

- **Ports** don't move, and neither do their saves. Leaf 0.14 changed them to run
  on the old system. Install PortMaster and your ports again on the new card. Most
  ports keep their saves in their own folder in `Roms/PORTS`, and you can copy
  those from your old card with a computer afterwards.
- **Settings, accounts and Wi-Fi networks** don't move either. Set those up again
  on the new card.
- **Apps** don't move. Install them again from Pak Rat.

## Finish your Saturn and Nintendo 64 games

Saturn games now run in Yabadabadoo, and Nintendo 64 games in arqN64. They don't
read the saves of YabaSanshiro and Mupen64Plus Standalone. To go on with a game,
press **X** on it, choose **Core**, and pick **YabaSanshiro Standalone** or
**Mupen64Plus Standalone**.

## You stopped halfway, or the battery ran out

The new card doesn't start until it's finished. Put both cards back in, open
**New Card** again and choose **Go On**. Files that are already there don't get
copied again, and New Card remembers if you chose to keep your games on your old
card.

## The download stops

If your Wi-Fi drops, New Card waits for a while and goes on by itself. If it gives
up, or if you stop it, choose **Go On** the next time. It continues where it was.

If New Card can't make a safe connection, check the date and time of your device.
Wi-Fi that asks you to sign in first, as in a hotel, doesn't work either.

New Card compares both files with the ones that were released before it erases
your card. A damaged one gets downloaded again.

## New Card asks for a charger that's connected

Your device has two USB ports. Use the one that charges it. A computer may not
charge it at all.

## Some files couldn't be copied

New Card leaves them out and tells you how many. They're still on your old card.
`.userdata/mlp1/newcard/engine.log` on your old card names them.

If your old card is formatted as ext4, it can hold two files whose names differ
only in upper and lower case, such as `Mario.png` and `mario.png`. The new card
can't, so only one of them gets copied.

## Build

You need Docker, Python 3.11 or later and git, on an arm64 computer, with a
[Catastrophe](https://github.com/Utility-Muffin-Research-Kitchen/Catastrophe)
checkout beside this one or in `CATASTROPHE_DIR`.

```
make package-platform PLATFORM=mlp1   build/mlp1/package/NewCard.pak
make package-smoke                    the same, zipped and checked
make test                             the engine, on made-up cards that lose power at every step,
                                      with downloads that go wrong
make test-ui                          the screens
make test-stock STOCK=/path/rootfs.img   the pak in the system your device came with
```

`pak/res/pair` names the one xylem image and the one Leaf zip New Card downloads
and makes cards from: xylem 0.3 and Leaf 1.0.0. It never looks for newer ones, so
a newer pair is a new release of New Card. `scripts/make-pair.py` writes it from the
two files and their addresses. Without the addresses the pair is for tests, and
`scripts/package-smoke.py --release` refuses it.

New Card is MIT licensed. The tools it brings have their own licenses, in
`licenses/` in the pak.
