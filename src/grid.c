// Reused from Dmitriy Dobrovolskiy's Slava/src/ui/ui_render.c (2026).
#include <math.h>
void choose_matrix_grid(int count, int win_w, int win_h, int *out_rows, int *out_cols) {
  if (!out_rows || !out_cols)
    return;
  *out_rows = 1;
  *out_cols = 1;
  if (count <= 0 || win_w <= 0 || win_h <= 0)
    return;

  const float win_ratio = (float)win_w / (float)win_h;
  const float target_aspect = 16.0f / 9.0f;

  int best_r = 1;
  int best_c = count;
  float best_score = -1e30f;

  int max_r = count;
  if (max_r < 1)
    max_r = 1;
  for (int r = 1; r <= max_r; r++) {
    int c = (count + r - 1) / r;
    if (c < 1)
      c = 1;
    if (r * c < count)
      continue;

    float cell_w = (float)win_w / (float)c;
    float cell_h = (float)win_h / (float)r;
    float area = cell_w * cell_h;

    float cell_aspect = (cell_h > 0.0f) ? (cell_w / cell_h) : target_aspect;
    float aspect_pen = (cell_aspect > 0.0f) ? (float)fabs(log(cell_aspect / target_aspect)) : 10.0f;
    float empty = (float)(r * c - count) / (float)(r * c);

    float score = area * (1.0f - 0.35f * aspect_pen - 0.6f * empty);

    float eps = 0.0001f * (best_score != 0.0f ? (float)fabs(best_score) : 1.0f);
    int prefer = 0;
    if (fabs(score - best_score) <= eps) {
      if (win_ratio >= 1.0f) {
        if (c >= r && !(best_c >= best_r))
          prefer = 1;
      } else {
        if (r >= c && !(best_r >= best_c))
          prefer = 1;
      }
      if ((r * c) < (best_r * best_c))
        prefer = 1;
    }

    if (score > best_score || prefer) {
      best_score = score;
      best_r = r;
      best_c = c;
    }
  }

  *out_rows = best_r;
  *out_cols = best_c;
}
