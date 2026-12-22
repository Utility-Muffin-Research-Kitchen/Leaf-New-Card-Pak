# New Card

Make a card with Leaf 1.0 in the second slot of your Miniloong Pocket 1, without
a computer. New Card erases the card you put there, sets it up, and copies your
games and saves to it. Then you swap the cards. Your old card stays as it is, so
you can always go back to it.

New Card is for a device that still runs the system it came with. Once yours runs
Leaf 1.0, you don't need it.

## Make your card

You need:

- A card of 16 GB or more. Everything on it gets erased.
- Your charger.
- Two files at the top of the card you use now, beside your `Roms` folder. New
  Card tells you their names when you open it.

1. Put the new card in the second slot and connect the charger.
2. Open **New Card** in **Apps** and press **A**.
3. Check **Card** and **On It Now**, so you know you're erasing the right one.
4. Choose what happens to your **Games and Saves**. **Copy to New Card** puts
   them on the new card. **Keep on Old Card** leaves the new card without games.
5. Press **A**, then hold **A** until the bar is full.
6. When your new card is ready, choose **Turn Off** and take both cards out. Put
   the new card in the main slot.

## What gets copied

`Roms`, `Images`, `BIOS`, `Saves`, `States`, `Cheats`, `Themes`, `Music`,
`Videos`, `Screenshots` and `Recordings`. New Card reads every file back from
the new card and compares it with the original.

Your settings, accounts, Wi-Fi networks and ports don't move. Set those up again
on the new card.

## You stopped halfway, or the battery ran out

The new card doesn't start until it's finished. Put both cards back in, open
**New Card** again and choose **Go On**. Files that are already there don't get
copied again.

## New Card asks for a charger that's connected

Your device has two USB ports. Use the one that charges it. A computer may not
charge it at all.

## Some files couldn't be read

New Card leaves them out and tells you how many. They're still on your old card.
`.userdata/mlp1/newcard/engine.log` on your old card names them.

## Build

You need Docker, Python 3.11 or later and git, on an arm64 computer, with a
[Catastrophe](https://github.com/Utility-Muffin-Research-Kitchen/Catastrophe)
checkout beside this one or in `CATASTROPHE_DIR`.

```
make package-platform PLATFORM=mlp1   build/mlp1/package/NewCard.pak
make package-smoke                    the same, zipped and checked
make test                             the engine, on made-up cards that lose power at every step
make test-ui                          the screens
make test-stock STOCK=/path/rootfs.img   the pak in the system your device came with
```

`pak/res/pair` names the one xylem image and the one Leaf zip New Card makes
cards from. `scripts/make-pair.py` writes it. The pair here is for tests, and
`scripts/package-smoke.py --release` refuses it.

New Card is MIT licensed. The tools it brings have their own licenses, in
`licenses/` in the pak.
