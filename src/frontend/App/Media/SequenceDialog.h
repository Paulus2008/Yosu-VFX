#pragma once

#include <QString>

class QWidget;

// How a picture sequence is read: its frame rate, its first and last number
// and what stands for a missing file (MediaAddress). Shows what the files
// hold. Returns the address with the choices, empty if cancelled.
QString editSequenceDialog(QWidget* parent, const QString& address);
