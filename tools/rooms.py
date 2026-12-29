"""The maps of Mega Man 2.

A stage is one long row of screens, 256x240 pixels each. It is cut into rooms: the camera
only moves inside the present one, and slides to the next through one of the exits.
The six Wily stages are the second part of the first six banks.

  bank = stage & 7
  $8500 screen * 64 -> 8 columns of 8 blocks (the last row is half hidden), $8000 block -> 4 squares
  of 16x16 pixels (upper left, lower left, upper right, lower right): b0-5 * 4 = first of 4 tiles,
  b6-7 = floor, ladder...; $8400 block -> colours, 2 bits for each square (upper left, upper right, lower
  left, lower right)
  $B400 room -> b0-4 screens - 1, b5-7 exits (1 right, 2 down, 4 up)
  $B600, $B700, $B800, $B900 enemy -> screen, x, y, type; $BA00, $BA40, $BA80, $BAC0 the same for items
  $BB00... 6 bytes for each value: where the stage goes on after a death (0-2, for a Wily stage 3-5)

  python tools/rooms.py             list the rooms
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rom import Rom  # noqa: E402

STAGES = ("Heat Man", "Air Man", "Wood Man", "Bubble Man", "Quick Man", "Flash Man", "Metal Man", "Crash Man",
          "Wily 1", "Wily 2", "Wily 3", "Wily 4", "Wily 5", "Wily 6")
AIR, SOLID = 0, 1               # b6-7 of a square; the others depend on the stage
FIRST_ROOM, FIRST_SCREEN = 0xBB30, 0xBB36


class Room:
    def __init__(self, stage, number, first, last, exits):
        self.stage, self.number, self.first, self.last, self.exits = stage, number, first, last, exits

    @property
    def screens(self):
        return self.last - self.first + 1

    def __repr__(self):
        return "%s room %d: screens %d-%d, exits %X" % (STAGES[self.stage], self.number, self.first, self.last, self.exits)


def layout(rom, bank, screen):
    """-> 8 rows of 8 blocks"""
    p = 0x8500 + screen * 64
    return [[rom.byte(bank, p + x * 8 + y) for x in range(8)] for y in range(8)]


def rooms_of(rom, stage):
    bank, out, first, number = stage & 7, [], 0, 0
    begin = rom.byte(bank, FIRST_ROOM + 3) if stage >= 8 else 0
    while rom.byte(bank, 0xB400 + number) != 0xFF:
        b = rom.byte(bank, 0xB400 + number)
        if stage >= 8 and number == begin:
            first = rom.byte(bank, FIRST_SCREEN + 3)    # in the last stage two screens are left out before it
        room = Room(stage, number, first, first + (b & 31), b >> 5)
        if number >= begin:
            out.append(room)
            if not room.exits and (stage != 12 or len(out) == 2):       # the room of the last boss
                break
        first, number = room.last + 1, number + 1
    if stage == 12:         # teleporters and a robot; then the teleporter to Wily's machine
        while rom.byte(bank, 0xB400 + number) != 0xFF:
            number += 1
        out += [Room(stage, number, 40, 40, 0), Room(stage, number + 1, 41, 41, 0)]
    return out


def all_rooms(rom):
    return [r for s in range(14) for r in rooms_of(rom, s)]


def squares(rom, stage, screen):
    """-> 15 rows of 16 kinds"""
    bank, blocks = stage & 7, layout(rom, stage & 7, screen)
    return [[rom.byte(bank, 0x8000 + blocks[y // 2][x // 2] * 4 + x % 2 * 2 + y % 2) >> 6 for x in range(16)] for y in range(15)]


def standing(rom, stage, screen):
    """places for Mega Man: x, y"""
    s = squares(rom, stage, screen)
    return [(x * 16 + 8, y * 16 - 12) for y in range(3, 14) for x in range(1, 15)
            if s[y][x] == SOLID and s[y - 1][x] == s[y - 2][x] == AIR]


if __name__ == "__main__":
    for r in all_rooms(Rom()):
        print(r)
