"""Native trainer menu: a game-style menu drawn by the game itself (gta6mod.draw + gta6mod.menu), so it shows in
captures and needs no overlay. Twin of sdk/luau/examples/native_menu (the same rows, keys and draw transcript).

Keys: F4 (or RB + D-pad left) opens and closes it; arrows / D-pad move; Enter / A selects; Left / Right change a
value; Backspace / B goes back. Players can rebind them in gta6mod_input.ini ("menu.native_trainer.*").

Offline run (mock world, keys pressed at the given ms), printing the last drawn frame:

    python -m gta6mod run sdk/examples/python/trainer_native_menu.py --ms 1700 --press KEY_F4@96 --press KEY_ENTER@160
        --press KEY_DOWN@224 --press KEY_ENTER@256 --press KEY_DOWN@320 --press KEY_LEFT@352 --press KEY_LEFT@384
        --press KEY_DOWN@448 --press KEY_RIGHT@480 --press KEY_DOWN@544 --press KEY_ENTER@576 --press KEY_DOWN@640
        --press KEY_LEFT@672 --press KEY_UP@736 --press KEY_ENTER@768 --press KEY_BACKSPACE@832
        --press KEY_DOWN@896+600 --press KEY_BACKSPACE@1600
"""
from gta6mod.game import Mod, clock, player, world

m = Mod("native_trainer")
menu = m.menu("Native Trainer")    # registers the menu keys; they are released when the mod stops

CLOCKS = ["Morning", "Noon", "Night"]
HOURS = [8, 12, 22]

# The menu shows these values; the rows below return the new value when the player changes one.
god = False
time_scale = 1.0
clock_choice = 1     # Noon
max_wanted = 5


@m.loop
def show_menu():                   # every tick: what is drawn lasts one frame
    global god, time_scale, clock_choice, max_wanted
    if not menu.begin():           # False while the menu is closed
        return

    new_god = menu.toggle("God mode", god, "You take no damage")
    if new_god != god:
        god = new_god
        player.ped().set_invincible(god)
        m.log("god mode ON" if god else "god mode OFF")

    if menu.button("Heal", "Back to full health"):
        player.ped().heal()
        m.log("healed")

    new_scale = menu.slider("Time scale", time_scale, 0.25, 1.0, 0.25)       # shown as "< 1.00 >"
    if new_scale != time_scale:
        time_scale = new_scale
        world.set_time_scale(time_scale)
        m.log(f"time scale {time_scale:.2f}")

    new_clock = menu.choice("Clock", clock_choice, CLOCKS)
    if new_clock != clock_choice:
        clock_choice = new_clock
        clock.set_time(HOURS[clock_choice])
        m.log(f"clock {HOURS[clock_choice]:02d}:00 ({CLOCKS[clock_choice]})")

    if menu.submenu("Wanted level", "Police settings"):    # a page of its own (Enter opens it, Backspace leaves)
        if menu.button("Clear wanted level"):
            player.clear_wanted()
            m.log("wanted level cleared")
        new_max = menu.slider("Max wanted level", max_wanted, 0, 5)          # whole numbers: shown as "< 5 >"
        if new_max != max_wanted:
            max_wanted = new_max
            player.set_max_wanted(max_wanted)
            m.log(f"max wanted level {max_wanted}")
        menu.end_submenu()

    menu.end()                     # draws the menu
