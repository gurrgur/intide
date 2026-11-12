import unittest

from wfde.common import view_rules as R


class ViewRulesTest(unittest.TestCase):
    def test_split_plain_app_ids(self):
        terms = R.split_terms('app_id is "chromium" | app_id is "code"')
        self.assertEqual(terms, ['app_id is "chromium"', 'app_id is "code"'])
        self.assertEqual([R.app_id_of(t) for t in terms], ["chromium", "code"])

    def test_none_and_empty(self):
        self.assertEqual(R.split_terms("none"), [])
        self.assertEqual(R.split_terms(""), [])
        self.assertEqual(R.join_terms([]), "none")

    def test_custom_terms_are_kept(self):
        text = 'app_id is "a" | (app_id is "b" | title contains "x|y") & app_id is "c"'
        terms = R.split_terms(text)
        self.assertEqual(terms, ['app_id is "a"', '(app_id is "b" | title contains "x|y") & app_id is "c"'])
        self.assertIsNone(R.app_id_of(terms[1]))

    def test_unbalanced_is_one_term(self):
        self.assertEqual(R.split_terms('app_id is "a" | (oops'), ['app_id is "a" | (oops'])
        self.assertEqual(R.split_terms('app_id is "a | b'), ['app_id is "a | b'])

    def test_add_and_remove(self):
        text = R.add_app("none", "google-chrome")
        self.assertEqual(text, 'app_id is "google-chrome"')
        self.assertEqual(R.add_app(text, "google-chrome"), text)
        text = R.add_app(text, "code")
        self.assertEqual(R.remove_term(text, 'app_id is "google-chrome"'), 'app_id is "code"')
        self.assertEqual(R.remove_term('app_id is "code"', 'app_id is "code"'), "none")

    def test_escaping_round_trip(self):
        term = R.app_term('we"ird\\id')
        self.assertEqual(R.app_id_of(term), 'we"ird\\id')
        self.assertEqual(R.split_terms(R.add_app('app_id is "a"', 'x|y')), ['app_id is "a"', 'app_id is "x|y"'])



class ContainsTermsTest(unittest.TestCase):
    def test_contains_terms_match_app_id_parts(self):
        criteria = 'app_id is "code" | app_id contains "chrome-" | title contains "x"'
        self.assertEqual(R.app_id_part_of('app_id contains "chrome-"'), "chrome-")
        self.assertIsNone(R.app_id_part_of('app_id is "chrome-"'))
        self.assertTrue(R.matches(criteria, "chrome-abcdefghijklmnopabcdefghijklmnop-Default"))
        self.assertTrue(R.matches(criteria, "code"))
        self.assertFalse(R.matches(criteria, "kitty"))

if __name__ == "__main__":
    unittest.main()
