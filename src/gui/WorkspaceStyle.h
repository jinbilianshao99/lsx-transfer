#pragma once

inline constexpr auto workspaceStyle = R"QSS(
QWidget#workspace { background: #f0f5fb; color: #172b45; }
QLabel { color: #172b45; }
QLabel#brand { font-size: 26px; font-weight: 700; }
QLabel#brandMark { background: #1562df; color: white; border-radius: 14px;
    font-size: 24px; font-weight: 700; }
QLabel#hostCaption, QLabel#peerAddress, QLabel#emptyDevices, QLabel#emptyQueue,
QLabel#connectionStatus { color: #526983; }
QLabel#sectionTitle { font-size: 17px; font-weight: 700; }
QLabel#peerTitle { font-size: 23px; font-weight: 700; }
QLabel#deviceCount { color: #245ca3; background: #edf5ff; border-radius: 10px;
    padding: 3px 9px; font-weight: 600; }
QFrame#devicePane, QFrame#peerCard, QFrame#activityCard {
    background: white; border: 1px solid #dbe5f0; border-radius: 17px; }
QFrame#peerCard[dragActive="true"] { background: #eaf4ff; border: 2px solid #347de7; }
QLabel#modeLabel { background: #edf5ff; color: #20559b; border-radius: 9px;
    padding: 5px 10px; font-weight: 600; }
QPushButton#primaryButton, QPushButton#secondaryButton, QPushButton#quietButton {
    border-radius: 9px; min-height: 22px; padding: 6px 13px;
    font-weight: 600; }
QPushButton#primaryButton { color: white; background: #1562df; border: 1px solid #1562df; }
QPushButton#primaryButton:hover { background: #1254c0; }
QPushButton#secondaryButton { color: #183556; background: white; border: 1px solid #cddbeb; }
QPushButton#quietButton { color: #255d9d; background: #eff5fd; border: 1px solid #eff5fd; }
QPushButton#secondaryButton:hover, QPushButton#quietButton:hover {
    background: #e7f1ff; border-color: #b4ceee; }
QPushButton#primaryButton:focus, QPushButton#secondaryButton:focus, QPushButton#quietButton:focus {
    border: 1px solid #699cec; }
QPushButton#primaryButton:disabled, QPushButton#secondaryButton:disabled {
    color: #596c83; background: #e9eff6; border-color: #e1e9f3; }
QListWidget#deviceList { background: transparent; border: 0; outline: 0; }
QTabWidget#activityTabs::pane { border: 0; border-top: 1px solid #e4edf5; }
QTabWidget#activityTabs QTabBar::tab { color: #516a85; background: white;
    border: 0; padding: 9px 12px; margin-right: 4px; }
QTabWidget#activityTabs QTabBar::tab:selected { color: #124fae;
    border-bottom: 2px solid #1968e3; font-weight: 700; }
QTabWidget#activityTabs QTabBar::tab:hover { color: #124fae; }
QTableWidget#transferPanel, QTableWidget#historyView { color: #203750; background: white;
    border: 0; gridline-color: #edf2f8; alternate-background-color: #f8fafd;
    selection-background-color: #e3efff; selection-color: #102f5b; }
QHeaderView::section { color: #435e7c; background: #f6f9fd; padding: 8px;
    border: 0; border-bottom: 1px solid #e3ebf5; font-weight: 600; }
QProgressBar { color: #203e62; background: #edf3fa; border: 0; border-radius: 6px;
    text-align: center; margin: 7px 8px; }
QProgressBar::chunk { background: #7bb6fa; border-radius: 6px; }
QStatusBar { background: #f0f5fb; color: #3b597a; border-top: 1px solid #dbe5f0; }
QDialog { background: #f9fbfe; }
QLineEdit, QComboBox, QSpinBox { color: #182f48; background: white;
    border: 1px solid #cddbeb; border-radius: 7px; padding: 5px; min-height: 20px; }
QLineEdit:focus, QComboBox:focus, QSpinBox:focus { border-color: #518cef; }
)QSS";
