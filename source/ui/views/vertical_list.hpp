#pragma once
#include "view.hpp"
#include <vector>

struct VerticalListView : public FixedWidthView {
public :
	VerticalListView (double x0, double y0, double width) : View(x0, y0), FixedWidthView(x0, y0, width) {}
	virtual ~VerticalListView () {}
	
	std::vector<View *> views;
	std::vector<int> draw_order;
	double margin = 0.0;
	
	void reset_holding_status_() override {
		for (auto view : views) view->reset_holding_status();
	}
	virtual void recursive_delete_subviews() override;
	
	// direct access to `views` is also allowed
	// this is just for method chaining mainly used immediately after the construction of the view
	VerticalListView *set_views(const std::vector<View *> &views) {
		this->views = views;
		return this;
	}
	VerticalListView *set_draw_order(const std::vector<int> &draw_order) {
		this->draw_order = draw_order;
		return this;
	}
	VerticalListView *set_margin(double margin) {
		this->margin = margin;
		return this;
	}
	
	float get_height() const override {
		float res = 0;
		for (auto view : views) res += view->get_height();
		res += std::max((int) views.size() - 1, 0) * margin;
		return res;
	}
	void on_scroll() override {
		for (auto view : views) view->on_scroll();
	}
	
	void draw_() const override;
	void update_(Hid_info key) override;
};

