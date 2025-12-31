// ttyx.cpp — ttyx (Teletype Editor) — minimal terminal text editor (raw mode, no ncurses)
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pedantic ttyx.cpp -o ttyx
// Usage: ./ttyx [file]

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

static constexpr int kTabStop = 4;

enum Key {
  KEY_NULL = 0,
  CTRL_A = 1, CTRL_B = 2, CTRL_C = 3, CTRL_D = 4, CTRL_E = 5, CTRL_F = 6,
  CTRL_G = 7, CTRL_H = 8, CTRL_I = 9, CTRL_J = 10, CTRL_K = 11, CTRL_L = 12,
  CTRL_M = 13, CTRL_N = 14, CTRL_O = 15, CTRL_P = 16, CTRL_Q = 17, CTRL_R = 18,
  CTRL_S = 19, CTRL_T = 20, CTRL_U = 21, CTRL_V = 22, CTRL_W = 23, CTRL_X = 24,
  CTRL_Y = 25, CTRL_Z = 26,
  ESC = 27,
  BACKSPACE = 127,
  ARROW_LEFT = 1000, ARROW_RIGHT, ARROW_UP, ARROW_DOWN,
  DEL_KEY, HOME_KEY, END_KEY, PAGE_UP, PAGE_DOWN
};

struct TermState {
  termios orig{};
  bool raw = false;
} g_term;

static void write_all(const std::string& s) {
  const char* p = s.c_str();
  size_t left = s.size();
  while (left) {
    ssize_t n = ::write(STDOUT_FILENO, p, left);
    if (n == -1) {
      if (errno == EINTR) continue;
      break;
    }
    p += n;
    left -= (size_t)n;
  }
}

static void disable_raw_mode() {
  if (g_term.raw) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_term.orig);
    g_term.raw = false;
  }
}

static void die(const char* msg) {
  disable_raw_mode();
  std::perror(msg);
  std::exit(1);
}

static void enable_raw_mode() {
  if (tcgetattr(STDIN_FILENO, &g_term.orig) == -1) die("tcgetattr");
  std::atexit(disable_raw_mode);

  termios raw = g_term.orig;
  raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
  raw.c_oflag &= ~(OPOST);
  raw.c_cflag |= (CS8);
  raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 1; // 100ms

  if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1) die("tcsetattr");
  g_term.raw = true;
}

static int read_key() {
  char c;
  while (true) {
    ssize_t n = ::read(STDIN_FILENO, &c, 1);
    if (n == 1) break;
    if (n == -1 && errno != EAGAIN) die("read");
  }

  if (c == '\x1b') {
    char seq[3];
    if (::read(STDIN_FILENO, &seq[0], 1) != 1) return ESC;
    if (::read(STDIN_FILENO, &seq[1], 1) != 1) return ESC;

    if (seq[0] == '[') {
      if (seq[1] >= '0' && seq[1] <= '9') {
        if (::read(STDIN_FILENO, &seq[2], 1) != 1) return ESC;
        if (seq[2] == '~') {
          switch (seq[1]) {
            case '1': return HOME_KEY;
            case '3': return DEL_KEY;
            case '4': return END_KEY;
            case '5': return PAGE_UP;
            case '6': return PAGE_DOWN;
            case '7': return HOME_KEY;
            case '8': return END_KEY;
          }
        }
      } else {
        switch (seq[1]) {
          case 'A': return ARROW_UP;
          case 'B': return ARROW_DOWN;
          case 'C': return ARROW_RIGHT;
          case 'D': return ARROW_LEFT;
          case 'H': return HOME_KEY;
          case 'F': return END_KEY;
        }
      }
    } else if (seq[0] == 'O') {
      switch (seq[1]) {
        case 'H': return HOME_KEY;
        case 'F': return END_KEY;
      }
    }
    return ESC;
  }

  return (unsigned char)c;
}

struct WinSize { int rows=24, cols=80; };

static WinSize get_window_size() {
  WinSize ws;
  struct winsize w;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) != -1 && w.ws_col != 0) {
    ws.rows = w.ws_row;
    ws.cols = w.ws_col;
  }
  return ws;
}

static bool is_space_char(unsigned char c) { return std::isspace(c) != 0; }

static std::string rtrim_copy(std::string s) {
  while (!s.empty() && is_space_char((unsigned char)s.back())) s.pop_back();
  return s;
}

struct Row {
  std::string chars;
  std::string render; // tabs expanded
};

struct Pos { int y=0, x=0; };

static bool pos_lt(const Pos& a, const Pos& b) {
  return (a.y < b.y) || (a.y == b.y && a.x < b.x);
}

struct Editor {
  std::string filename;
  bool modified = false;

  // prefs
  bool trim_ws_on_save = true;
  bool ensure_newline_eof = true;

  // cursor
  int cx = 0, cy = 0;
  int rx = 0;
  int rowoff = 0, coloff = 0;
  int screenrows = 0, screencols = 0;

  // line numbers gutter
  int gutter_w = 1; // digits
  int gutter_len() const { return gutter_w + 3; } // "NN | "

  // content
  std::vector<Row> rows;

  // messages
  std::string status_msg;
  long status_time = 0;
  int quit_times = 0;

  // search
  std::string last_query;
  int last_match_row = -1;
  int last_match_col = -1;

  // selection
  bool selecting = false;
  Pos sel_a{}, sel_b{};
  std::string clipboard; // internal clipboard

  void set_status(const std::string& s) {
    status_msg = s;
    status_time = (long)time(nullptr);
  }

  int digits_of(int n) const {
    int d = 1;
    while (n >= 10) { n /= 10; d++; }
    return d;
  }

  void update_gutter_width() {
    int lines = std::max(1, (int)rows.size());
    gutter_w = digits_of(lines);
  }

  int text_cols() const {
    int tc = screencols - gutter_len();
    if (tc < 1) tc = 1;
    return tc;
  }

  void update_window_size() {
    WinSize ws = get_window_size();
    screencols = ws.cols;
    screenrows = ws.rows - 2;
    if (screenrows < 1) screenrows = 1;
    if (screencols < 20) screencols = 20;
    update_gutter_width();
  }

  static int row_cx_to_rx(const Row& row, int cx) {
    int rx = 0;
    for (int j = 0; j < cx && j < (int)row.chars.size(); j++) {
      if (row.chars[j] == '\t') rx += (kTabStop - (rx % kTabStop));
      else rx++;
    }
    return rx;
  }

  static void update_render(Row& row) {
    row.render.clear();
    row.render.reserve(row.chars.size());
    int rx = 0;
    for (char c : row.chars) {
      if (c == '\t') {
        int spaces = kTabStop - (rx % kTabStop);
        for (int i = 0; i < spaces; i++) { row.render.push_back(' '); rx++; }
      } else {
        row.render.push_back(c);
        rx++;
      }
    }
  }

  void insert_row(int at, const std::string& s) {
    if (at < 0 || at > (int)rows.size()) return;
    Row r;
    r.chars = s;
    update_render(r);
    rows.insert(rows.begin() + at, std::move(r));
    modified = true;
    update_gutter_width();
  }

  void row_insert_char(Row& row, int at, int c) {
    if (at < 0 || at > (int)row.chars.size()) at = (int)row.chars.size();
    row.chars.insert(row.chars.begin() + at, (char)c);
    update_render(row);
    modified = true;
  }

  void row_del_char(Row& row, int at) {
    if (at < 0 || at >= (int)row.chars.size()) return;
    row.chars.erase(row.chars.begin() + at);
    update_render(row);
    modified = true;
  }

  void del_row(int at) {
    if (at < 0 || at >= (int)rows.size()) return;
    rows.erase(rows.begin() + at);
    modified = true;
    update_gutter_width();
  }

  void clear_selection() { selecting = false; }

  bool has_selection() const {
    if (!selecting) return false;
    Pos a = sel_a, b = sel_b;
    if (pos_lt(b, a)) std::swap(a, b);
    return !(a.y == b.y && a.x == b.x);
  }

  void selection_range(Pos& a, Pos& b) const {
    a = sel_a; b = sel_b;
    if (pos_lt(b, a)) std::swap(a, b);
  }

  void select_all() {
    if (rows.empty()) { selecting = false; return; }
    selecting = true;
    sel_a = {0, 0};
    int lasty = (int)rows.size() - 1;
    sel_b = {lasty, (int)rows[lasty].chars.size()};
    set_status("Selected all");
  }

  std::string get_text_range(Pos a, Pos b) const {
    if (pos_lt(b, a)) std::swap(a, b);
    if (rows.empty()) return "";

    a.y = std::clamp(a.y, 0, (int)rows.size()-1);
    b.y = std::clamp(b.y, 0, (int)rows.size()-1);

    std::string out;
    for (int y = a.y; y <= b.y; y++) {
      const std::string& line = rows[y].chars;
      int startx = (y == a.y) ? std::clamp(a.x, 0, (int)line.size()) : 0;
      int endx   = (y == b.y) ? std::clamp(b.x, 0, (int)line.size()) : (int)line.size();
      if (endx < startx) std::swap(startx, endx);

      out.append(line.substr((size_t)startx, (size_t)(endx - startx)));
      if (y != b.y) out.push_back('\n');
    }
    return out;
  }

  void delete_range(Pos a, Pos b) {
    if (pos_lt(b, a)) std::swap(a, b);
    if (rows.empty()) return;

    a.y = std::clamp(a.y, 0, (int)rows.size()-1);
    b.y = std::clamp(b.y, 0, (int)rows.size()-1);

    if (a.y == b.y) {
      Row& row = rows[a.y];
      int startx = std::clamp(a.x, 0, (int)row.chars.size());
      int endx   = std::clamp(b.x, 0, (int)row.chars.size());
      if (endx < startx) std::swap(startx, endx);
      row.chars.erase((size_t)startx, (size_t)(endx - startx));
      update_render(row);
    } else {
      Row& first = rows[a.y];
      Row& last  = rows[b.y];

      int startx = std::clamp(a.x, 0, (int)first.chars.size());
      int endx   = std::clamp(b.x, 0, (int)last.chars.size());

      std::string left = first.chars.substr(0, (size_t)startx);
      std::string right = last.chars.substr((size_t)endx);

      for (int y = b.y; y > a.y; y--) del_row(y);
      rows[a.y].chars = left + right;
      update_render(rows[a.y]);
    }

    modified = true;
    cy = a.y;
    cx = a.x;
    if (cy < 0) cy = 0;
    if (cy >= (int)rows.size()) cy = (int)rows.size() - 1;
    if (cy >= 0 && cy < (int)rows.size()) {
      cx = std::clamp(cx, 0, (int)rows[cy].chars.size());
    } else {
      cx = 0;
    }
  }

  void delete_selection_if_any() {
    if (!has_selection()) return;
    Pos a, b; selection_range(a, b);
    delete_range(a, b);
    clear_selection();
  }

  void copy_selection_or_line() {
    if (has_selection()) {
      Pos a, b; selection_range(a, b);
      clipboard = get_text_range(a, b);
      set_status("Copied selection");
      return;
    }
    if (cy >= 0 && cy < (int)rows.size()) {
      clipboard = rows[cy].chars + "\n";
      set_status("Copied line");
    }
  }


  void paste_clipboard() {
    if (clipboard.empty()) { set_status("Clipboard empty"); return; }
    if (has_selection()) delete_selection_if_any();

    std::stringstream ss(clipboard);
    std::string line;
    bool first = true;

    while (std::getline(ss, line)) {
      if (first) {
        if (cy == (int)rows.size()) insert_row((int)rows.size(), "");
        Row& row = rows[cy];
        row.chars.insert((size_t)cx, line);
        update_render(row);
        cx += (int)line.size();
        first = false;
      } else {
        insert_newline();
        Row& row = rows[cy];
        row.chars.insert((size_t)cx, line);
        update_render(row);
        cx += (int)line.size();
      }
      modified = true;
    }
    set_status("Pasted");
  }

  void insert_char(int c) {
    if (has_selection()) delete_selection_if_any();
    if (cy == (int)rows.size()) insert_row((int)rows.size(), "");
    row_insert_char(rows[cy], cx, c);
    cx++;
  }

  void insert_newline() {
    if (has_selection()) delete_selection_if_any();

    if (cx == 0) {
      insert_row(cy, "");
    } else {
      Row& row = rows[cy];
      std::string right = row.chars.substr((size_t)cx);
      row.chars.erase((size_t)cx);
      update_render(row);
      insert_row(cy + 1, right);
    }
    cy++;
    cx = 0;
  }

  void del_char() {
    if (has_selection()) { delete_selection_if_any(); return; }
    if (cy == (int)rows.size()) return;
    if (cx == 0 && cy == 0) return;

    Row& row = rows[cy];
    if (cx > 0) {
      row_del_char(row, cx - 1);
      cx--;
    } else {
      int prev_len = (int)rows[cy - 1].chars.size();
      rows[cy - 1].chars += row.chars;
      update_render(rows[cy - 1]);
      del_row(cy);
      cy--;
      cx = prev_len;
    }
  }

  std::string rows_to_string() const {
    std::string out;
    for (size_t i = 0; i < rows.size(); i++) {
      out += rows[i].chars;
      if (i + 1 < rows.size()) out.push_back('\n');
    }
    return out;
  }

  void apply_save_fixes(std::string& text) const {
    if (trim_ws_on_save) {
      std::stringstream in(text);
      std::string out;
      std::string line;
      bool first = true;
      while (std::getline(in, line)) {
        if (!first) out.push_back('\n');
        first = false;
        out += rtrim_copy(line);
      }
      text = out;
    }
    if (ensure_newline_eof) {
      if (text.empty() || text.back() != '\n') text.push_back('\n');
    }
  }

  static bool file_exists(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0;
  }

  static bool copy_file_best_effort(const std::string& src, const std::string& dst) {
    std::ifstream in(src, std::ios::binary);
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!in || !out) return false;
    out << in.rdbuf();
    return (bool)out;
  }

  bool save() {
    if (filename.empty()) {
      set_status("No filename. Run: ttyx /path/to/file");
      return false;
    }

    std::string text = rows_to_string();
    apply_save_fixes(text);

    if (file_exists(filename)) (void)copy_file_best_effort(filename, filename + ".bak");

    std::string tmp = filename + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd == -1) {
      set_status("Save failed: " + std::string(std::strerror(errno)));
      return false;
    }

    const char* p = text.c_str();
    size_t left = text.size();
    while (left) {
      ssize_t n = ::write(fd, p, left);
      if (n == -1) {
        if (errno == EINTR) continue;
        ::close(fd);
        ::unlink(tmp.c_str());
        set_status("Save failed: " + std::string(std::strerror(errno)));
        return false;
      }
      p += n;
      left -= (size_t)n;
    }

    ::fsync(fd);
    ::close(fd);

    if (::rename(tmp.c_str(), filename.c_str()) == -1) {
      ::unlink(tmp.c_str());
      set_status("Save failed (rename): " + std::string(std::strerror(errno)));
      return false;
    }

    modified = false;
    set_status("Saved: " + filename);
    return true;
  }

  bool open(const std::string& path) {
    filename = path;
    rows.clear();
    cx = cy = rx = 0;
    rowoff = coloff = 0;
    clear_selection();

    std::ifstream f(path);
    if (!f.good()) {
      modified = false;
      update_gutter_width();
      set_status("New file: " + path);
      return true;
    }

    std::string line;
    while (std::getline(f, line)) insert_row((int)rows.size(), line);
    modified = false;
    update_gutter_width();
    set_status("Opened: " + path);
    return true;
  }

  void scroll() {
    rx = 0;
    if (cy < (int)rows.size()) rx = row_cx_to_rx(rows[cy], cx);

    if (cy < rowoff) rowoff = cy;
    if (cy >= rowoff + screenrows) rowoff = cy - screenrows + 1;

    int tc = text_cols();
    if (rx < coloff) coloff = rx;
    if (rx >= coloff + tc) coloff = rx - tc + 1;
  }

  bool selection_contains(int y, int x) const {
    if (!has_selection()) return false;
    Pos a, b; selection_range(a, b);
    Pos p{y, x};
    return !pos_lt(p, a) && pos_lt(p, b);
  }

  void draw_rows(std::string& ab) {
    auto draw_gutter = [&](int lineno_1based, bool has_line, bool is_cursor_line) {
      // "   12 | " (width gutter_w, then " | ")
      // Optional: invert current line gutter for visibility.
      if (is_cursor_line) ab += "\x1b[7m";

      std::string g;
      if (has_line) {
        std::string num = std::to_string(lineno_1based);
        int pad = gutter_w - (int)num.size();
        g.append((size_t)pad, ' ');
        g += num;
      } else {
        g.append((size_t)gutter_w, ' ');
      }
      g += " | ";
      ab += g;

      if (is_cursor_line) ab += "\x1b[m";
    };

    const int tc = text_cols();

    for (int y = 0; y < screenrows; y++) {
      int filerow = y + rowoff;

      if (filerow >= (int)rows.size()) {
        draw_gutter(0, false, false);
        ab += "\x1b[K\r\n";
        continue;
      }

      bool is_cursor_line = (filerow == cy);
      draw_gutter(filerow + 1, true, is_cursor_line);

      const std::string& line = rows[filerow].render;

      int vis_start = coloff;
      int vis_end = coloff + tc;
      if (vis_end < vis_start) vis_end = vis_start;

      int len = (int)line.size();
      int draw_from = std::clamp(vis_start, 0, len);
      int draw_to   = std::clamp(vis_end,   0, len);

      if (!has_selection()) {
        if (draw_to > draw_from) ab.append(line.data() + draw_from, (size_t)(draw_to - draw_from));
        ab += "\x1b[K\r\n";
        continue;
      }

      // selection invert (tabs may drift slightly; fine for Ctrl+A workflows)
      for (int i = draw_from; i < draw_to; i++) {
        bool sel = selection_contains(filerow, i);
        if (sel) ab += "\x1b[7m";
        ab.push_back(line[(size_t)i]);
        if (sel) ab += "\x1b[m";
      }

      ab += "\x1b[K\r\n";
    }
  }

  void draw_status_bar(std::string& ab) {
    ab += "\x1b[7m";
    std::stringstream ss;
    int line = cy + 1;
    int col = (cy < (int)rows.size()) ? (cx + 1) : 1;
    ss << "Ln " << line << ", Col " << col;
    if (!filename.empty()) ss << "  —  " << filename;
    if (modified) ss << "  (modified)";
    std::string s = ss.str();
    if ((int)s.size() > screencols) s.resize((size_t)screencols);
    ab += s;
    while ((int)s.size() < screencols) { ab.push_back(' '); s.push_back(' '); }
    ab += "\x1b[m\r\n";
  }

  void draw_message_bar(std::string& ab) {
    ab += "\x1b[K";
    long now = (long)time(nullptr);
    if (!status_msg.empty() && (now - status_time) < 5) {
      std::string msg = status_msg;
      if ((int)msg.size() > screencols) msg.resize((size_t)screencols);
      ab += msg;
    }
  }

  void refresh_screen() {
    scroll();
    std::string ab;
    ab.reserve((size_t)(screenrows + 3) * (size_t)screencols);

    ab += "\x1b[?25l";
    ab += "\x1b[H";

    draw_rows(ab);
    draw_status_bar(ab);
    draw_message_bar(ab);

    int cx_screen = (rx - coloff) + 1 + gutter_len();
    int cy_screen = (cy - rowoff) + 1;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "\x1b[%d;%dH", cy_screen, cx_screen);
    ab += buf;

    ab += "\x1b[?25h";
    write_all(ab);
  }

  std::string prompt(const std::string& p) {
    std::string input;
    while (true) {
      set_status(p + input + " (ESC to cancel)");
      refresh_screen();

      int c = read_key();
      if (c == ESC) { set_status(""); return ""; }
      if (c == '\r') { set_status(""); return input; }
      if (c == BACKSPACE || c == DEL_KEY) {
        if (!input.empty()) input.pop_back();
      } else if (!iscntrl(c) && c < 128) {
        input.push_back((char)c);
      }
    }
  }

  void move_cursor(int key) {
    clear_selection(); // predictable: selection is only for Ctrl+A workflows

    Row* row = (cy >= 0 && cy < (int)rows.size()) ? &rows[cy] : nullptr;

    switch (key) {
      case ARROW_LEFT:
        if (cx != 0) cx--;
        else if (cy > 0) { cy--; cx = (int)rows[cy].chars.size(); }
        break;
      case ARROW_RIGHT:
        if (row && cx < (int)row->chars.size()) cx++;
        else if (row && cx == (int)row->chars.size() && cy + 1 < (int)rows.size()) { cy++; cx = 0; }
        break;
      case ARROW_UP:
        if (cy != 0) cy--;
        break;
      case ARROW_DOWN:
        if (cy + 1 < (int)rows.size()) cy++;
        break;
    }

    row = (cy >= 0 && cy < (int)rows.size()) ? &rows[cy] : nullptr;
    int rowlen = row ? (int)row->chars.size() : 0;
    if (cx > rowlen) cx = rowlen;
  }

  void find() {
    std::string query = prompt("Find: ");
    if (query.empty()) return;
    last_query = query;
    last_match_row = -1;
    last_match_col = -1;
    find_next(+1);
  }

  void find_next(int dir) {
    if (last_query.empty() || rows.empty()) return;

    int start = (last_match_row == -1) ? cy : last_match_row;
    for (int i = 0; i < (int)rows.size(); i++) {
      int r = start + dir * i;
      if (r < 0) r += (int)rows.size();
      if (r >= (int)rows.size()) r -= (int)rows.size();

      const std::string& hay = rows[r].chars;
      size_t pos = hay.find(last_query);
      if (pos != std::string::npos) {
        last_match_row = r;
        last_match_col = (int)pos;
        cy = r;
        cx = (int)pos;
        set_status("Match: " + last_query);
        return;
      }
    }
    set_status("Not found: " + last_query);
  }

  void goto_line() {
    std::string s = prompt("Go to line (1-based): ");
    if (s.empty()) return;
    int ln = std::atoi(s.c_str());
    if (ln <= 0) return;
    if (ln > (int)rows.size()) ln = (int)rows.size();
    cy = std::max(0, ln - 1);
    cx = 0;
  }

  void replace_line() {
    if (cy < 0 || cy >= (int)rows.size()) {
      if (rows.empty()) insert_row(0, "");
      cy = 0; cx = 0;
    }
    std::string s = prompt("Replace line: ");
    // (prompt returns "" on ESC or empty Enter; acceptable for this tool)
    rows[cy].chars = s;
    update_render(rows[cy]);
    cx = std::clamp(cx, 0, (int)rows[cy].chars.size());
    modified = true;
    clear_selection();
    set_status("Line replaced");
  }

  void process_keypress() {
    int c = read_key();

    switch (c) {
      case CTRL_Q:
        if (modified && quit_times < 1) {
          quit_times++;
          set_status("Unsaved changes. Press Ctrl+Q again to quit.");
          return;
        }
        write_all("\x1b[2J\x1b[H");
        std::exit(0);

      case CTRL_S:
        save();
        quit_times = 0;
        break;

      case CTRL_F:
        find();
        quit_times = 0;
        break;

      case CTRL_G:
        goto_line();
        quit_times = 0;
        break;

      case CTRL_H:
        replace_line();
        quit_times = 0;
        break;

      case CTRL_A:
        select_all();
        quit_times = 0;
        break;

      case CTRL_C:
        copy_selection_or_line();
        quit_times = 0;
        break;

      case CTRL_V:
        paste_clipboard();
        quit_times = 0;
        break;

      case HOME_KEY:
        cx = 0;
        clear_selection();
        quit_times = 0;
        break;

      case END_KEY:
        if (cy < (int)rows.size()) cx = (int)rows[cy].chars.size();
        clear_selection();
        quit_times = 0;
        break;

      case PAGE_UP:
      case PAGE_DOWN: {
        clear_selection();
        if (c == PAGE_UP) cy = rowoff;
        else cy = rowoff + screenrows - 1;
        if (cy > (int)rows.size()) cy = (int)rows.size();

        int times = screenrows;
        while (times--) move_cursor(c == PAGE_UP ? ARROW_UP : ARROW_DOWN);
        quit_times = 0;
      } break;

      case ARROW_UP:
      case ARROW_DOWN:
      case ARROW_LEFT:
      case ARROW_RIGHT:
        move_cursor(c);
        quit_times = 0;
        break;

      case DEL_KEY:
        if (has_selection()) delete_selection_if_any();
        else { move_cursor(ARROW_RIGHT); del_char(); }
        quit_times = 0;
        break;

      case BACKSPACE:
        if (has_selection()) delete_selection_if_any();
        else del_char();
        quit_times = 0;
        break;

      case '\r':
        insert_newline();
        quit_times = 0;
        break;

      default:
        if (!iscntrl(c) && c < 128) {
          insert_char(c);
          quit_times = 0;
        } else if (c == CTRL_N) {
          find_next(+1);
        } else if (c == CTRL_P) {
          find_next(-1);
        }
        break;
    }
  }
};

static Editor g_ed;

static void handle_sigwinch(int) {
  g_ed.update_window_size();
}

static void handle_sigexit(int) {
  write_all("\x1b[2J\x1b[H\x1b[?25h");
  std::exit(0);
}

} // namespace

int main(int argc, char** argv) {
  enable_raw_mode();

  std::signal(SIGWINCH, handle_sigwinch);
  std::signal(SIGINT, handle_sigexit);
  std::signal(SIGTERM, handle_sigexit);

  g_ed.update_window_size();

  if (argc >= 2) g_ed.open(argv[1]);
  else g_ed.set_status("Run with a file: ttyx /path/to/file");

  while (true) {
    g_ed.refresh_screen();
    g_ed.process_keypress();
  }
}
