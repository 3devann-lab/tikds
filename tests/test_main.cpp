#include "test.hpp"

int main(int argc, char **argv) {
	std::string filter = argc > 1 ? argv[1] : "";
	int run = 0;
	for (auto &c : test::cases()) {
		if (filter.size() && std::string(c.name).find(filter) == std::string::npos) continue;
		int before = test::failures();
		c.fn();
		run++;
		std::cout << (test::failures() == before ? "[ OK ] " : "[FAIL] ") << c.name << "\n";
	}
	std::cout << run << " tests, " << test::failures() << " failed checks\n";
	return test::failures() ? 1 : 0;
}
