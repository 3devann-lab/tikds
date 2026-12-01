#include "headers.hpp"
#include "ui/views/vertical_list.hpp"

void VerticalListView::recursive_delete_subviews() {
	for (auto view : views) {
		view->recursive_delete_subviews();
		delete view;
	}
	views.clear();
}

void VerticalListView::draw_() const {
	if (!draw_order.size()) {
		double y_offset = y0;
		for (auto view : views) {
			double y_bottom = y_offset + view->get_height();
			if (y_bottom >= 0 && y_offset < 240) view->draw(x0, y_offset);
			y_offset = y_bottom + margin;
		}
	} else {
		std::vector<float> y_pos(views.size() + 1, y0);
		for (size_t i = 0; i < views.size(); i++) y_pos[i + 1] = y_pos[i] + views[i]->get_height() + margin;
		for (auto i : draw_order) if (y_pos[i + 1] >= 0 && y_pos[i] < 240) views[i]->draw(x0, y_pos[i]);
	}
}
void VerticalListView::update_(Hid_info key) {
	double y_offset = y0;
	for (auto view : views) {
		double y_bottom = y_offset + view->get_height();
		if (y_bottom >= 0 && y_offset < 240) view->update(key, x0, y_offset);
		y_offset = y_bottom + margin;
	}
}
