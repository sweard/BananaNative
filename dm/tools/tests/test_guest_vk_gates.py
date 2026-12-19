"""The guest Vulkan layer's per-game fixes (dm/gfx/vk_android/vka_guest.c) are on only where a profile's guest_vk names them: game.py emits DM_GAME_GVK_<WORD> 0 / 1
for every profile and refuses unknown words, each switch's default is its macro (no literal, no title ID), and with a word off the layer's calls go to the driver
as the game made them (each gate returns before the fix's own work). Reads the sources; no compiler, driver or device."""
from pathlib import Path
import sys
import unittest

REPO = Path(__file__).resolve().parents[3]
SOURCE = REPO / 'dm/gfx/vk_android/vka_guest.c'
sys.path.insert(0, str(REPO / 'dm/games'))
import game  # noqa: E402

WORDS = ('mailbox',)
SWITCHES = (('MAILBOX', 'MAILBOX'),)   # (switch DM_VK_GUEST_<name>, its default DM_GAME_GVK_<macro>)


def between(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


class GuestVkGates(unittest.TestCase):
    def setUp(self):
        self.src = SOURCE.read_text(encoding='utf-8')

    def test_words(self):
        self.assertEqual(game.GUEST_VK, WORDS)

    def test_headers(self):   # each profile's macros are its own guest_vk words
        for g in game.all_games():
            h = game.header(g)
            have = g.words('guest_vk', '') or []
            for w in WORDS:
                self.assertIn(f'#define DM_GAME_GVK_{w.upper()} {int(w in have)}', h, g.id)

    def with_words(self, words):   # a profile with no guest_vk of its own, given these words
        g = next(x for x in game.all_games() if not x.words('guest_vk', '') and not x.get('programs', ''))
        get = g.get
        g.get = lambda k, d=None: words if k == 'guest_vk' else get(k, d)
        self.addCleanup(lambda: g.__dict__.pop('get', None))
        return g

    def test_words_on_a_made_up_profile(self):
        h = game.header_one(self.with_words('mailbox'))
        for w in WORDS:
            self.assertIn(f'#define DM_GAME_GVK_{w.upper()} {int(w in ("mailbox",))}', h)

    def test_unknown_or_repeated_word(self):
        for bad in ('mailbox resolve', 'mailbox mailbox'):
            with self.assertRaises(SystemExit): game.header_one(self.with_words(bad))

    def test_defaults(self):
        s = self.src
        for w in WORDS:
            self.assertIn(f'#ifndef DM_GAME_GVK_{w.upper()}\n#define DM_GAME_GVK_{w.upper()} 0\n#endif', s)
        for name, macro in SWITCHES:
            self.assertEqual(s.count(f'VKA_ENV("DM_VK_GUEST_{name}", '), 1, name)
            self.assertIn(f'VKA_ENV("DM_VK_GUEST_{name}", DM_GAME_GVK_{macro})', s)

    def test_mailbox_off(self):   # FIFO alone
        self.assertIn('const uint32_t k = mb ? 2 : 1;', between(self.src, 'GV(vkGetPhysicalDeviceSurfacePresentModesKHR', '\n}\n'))


if __name__ == '__main__':
    unittest.main()
