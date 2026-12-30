// SPDX-License-Identifier: GPL-2.0-or-later
// The display on the machine's front panel, drawn as a small LCD in the status
// bar: a line of text, and a bar for each processor that shows how busy it is.
#pragma once

#include <QWidget>

#include "machine/machine.h"

namespace vb::app {

class PanelDisplay : public QWidget {
public:
    PanelDisplay();
    void show_display(const Machine::PanelDisplay& d);
    QSize sizeHint() const override;

private:
    void paintEvent(QPaintEvent*) override;
    int bars_width() const;

    Machine::PanelDisplay shown_;
};

}  // namespace vb::app
