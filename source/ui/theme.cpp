#include "headers.hpp"
#include "ui/theme.hpp"

const theme::Palette &theme::current() {
	return var_night_mode ? DARK : LIGHT;
}
