#pragma once
// '#' lit, '.' transparent. 20 x 14 cat, drawn at 4 px per dot.
const char *const CAT[] = {
  "..#..............#..",
  "..##............##..",
  "..###..........###..",
  "..################..",
  ".##################.",
  "####################",
  "####################",
  "####################",
  "####################",
  "####################",
  "####################",
  ".##################.",
  "..################..",
  "....####....####....",
};
enum Face { OPEN, SHUT, JOY, TIRED };

void box(int x, int y, int w, int h, int color) {
  u8g2.setDrawColor(color);
  u8g2.drawBox(x, y, w, h);
  u8g2.setDrawColor(1);
}

void cat(int x, int y, int s, Face f) {
  for (int r = 0; r < 14; r++)
    for (int c = 0; c < 20; c++)
      if (CAT[r][c] == '#') u8g2.drawBox(x + c * s, y + r * s, s, s);
  auto cut = [&](int c, int r, int w, int h) { box(x + c * s, y + r * s, w * s, h * s, 0); };
  for (int e = 4; e <= 13; e += 9) {
    if (f == OPEN) {                         // big eyes with a sparkle
      cut(e, 6, 3, 4);
      box(x + (e + 1) * s + s / 2, y + 6 * s + s / 2, s, s, 1);
    }
    if (f == SHUT) cut(e, 8, 3, 1);
    if (f == JOY) { cut(e + 1, 7, 1, 1); cut(e, 8, 1, 1); cut(e + 2, 8, 1, 1); }
    if (f == TIRED) cut(e - 1, 8, 4, 1);
  }
  if (f != TIRED) {
    cut(8, 9, 1, 1); cut(11, 9, 1, 1);       // w mouth
    cut(9, 10, 2, 1);
    for (int i = 0; i < 2; i++) {            // blushing cheeks
      cut(1 + i * 2, 10, 1, 1); cut(16 + i * 2, 10, 1, 1);
    }
  } else cut(9, 10, 2, 1);
}

void heart(int x, int y) {
  box(x, y, 3, 3, 1); box(x + 5, y, 3, 3, 1);
  box(x, y + 2, 8, 3, 1); box(x + 2, y + 5, 4, 2, 1);
}
void note(int x, int y) { box(x + 4, y, 2, 9, 1); box(x + 6, y, 3, 2, 1); box(x, y + 7, 6, 4, 1); }
void sparkle(int x, int y, int n) { box(x - n, y, 2 * n + 1, 1, 1); box(x, y - n, 1, 2 * n + 1, 1); }

bool blinking(unsigned long t) { return t % 3300 < 150; }

// cat fills x 0..79; props live in the right-hand column (84..127)
void drawScene(int mood, unsigned long t) {
  int beat = (t / 350) % 2;
  if (mood == 0) {                           // chilling: swaying to music
    cat(beat * 4, 8 - beat, 4, (t / 2800) % 2 ? JOY : (blinking(t) ? SHUT : OPEN));
    note(90, 40 - (t / 90) % 24);
    note(112, 48 - (t / 90 + 12) % 30);
  } else if (mood == 1) {                    // basketball
    int p = t % 720, up = p * (720 - p) * 28 / 129600;
    cat(0, up > 20 ? 6 : 8, 4, JOY);
    u8g2.drawDisc(106, 54 - up, 9);
    box(97, 54 - up, 19, 1, 0); box(106, 45 - up, 1, 19, 0);
  } else if (mood == 2 || mood == 3) {       // coding / studying
    cat(0, 8 + (t / 700) % 2, 4, blinking(t) ? SHUT : OPEN);
    if (mood == 2) {
      u8g2.drawFrame(84, 32, 44, 26); box(82, 58, 46, 4, 1);
      for (int i = 0; i < 3; i++) box(88 + i * 4, 37 + i * 6, (t / 90 + i * 11) % 28, 2, 1);
    } else {
      u8g2.drawFrame(84, 40, 22, 22); u8g2.drawFrame(105, 40, 22, 22);
      for (int i = 45; i < 60; i += 5) { box(88, i, 14, 2, 1); box(109, i, 14, 2, 1); }
    }
  } else {                                   // existing
    cat(0, 9, 4, TIRED);
    for (int i = 0; i < 3; i++) if ((t / 600) % 4 > i) box(88 + i * 12, 40, 4, 4, 1);
  }
}

// focus: cheering you on. break: party
void drawPomodoro(unsigned long t, bool rest, unsigned long left, int bar) {
  int hop = (t / (rest ? 220 : 500)) % 2 * (rest ? 4 : 1);
  cat(1, 16 - hop, 3, rest || (t / 2500) % 2 ? JOY : (blinking(t) ? SHUT : OPEN));
  if (rest) { heart(8, 2 + hop); heart(46, 6 - hop); }
  else { sparkle(6, 10, (t / 200) % 4); sparkle(58, 8, (t / 200 + 2) % 4); }
  char clock[8];
  snprintf(clock, sizeof(clock), "%02lu:%02lu", left / 60, left % 60);
  u8g2.drawStr(78, 16, rest ? "yay, rest" : "you got it");
  u8g2.setFont(u8g2_font_logisoso18_tn);
  u8g2.drawStr(68, 42, clock);
  u8g2.setFont(u8g2_font_6x10_tf);
  u8g2.drawFrame(0, 58, 128, 6);
  box(2, 60, bar, 2, 1);
}
