"""The system language the game reads comes from SPARTAN_LANGUAGE."""
import unittest

from paths import ROOT


class PolishLanguageTest(unittest.TestCase):
    def test_system_service_contract_maps_parameter_1_to_spartanport_language(self):
        services_src = (ROOT / 'src' / 'runtime_services.c').read_text(encoding='utf-8')
        # SystemService system_param: case 1 returns language()
        self.assertRegex(services_src, r'case\s+1:\s*\*value\s*=\s*language\(\);')
        # language() parses getenv("SPARTAN_LANGUAGE")
        self.assertRegex(services_src, r'getenv\("SPARTAN_LANGUAGE"\)')


if __name__ == '__main__':
    unittest.main()
