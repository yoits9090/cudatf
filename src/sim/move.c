#include "match.h"

typedef struct {
  const ft_collision *scene;
  ft_nearby *nearby;
} motion;

static ft_hit sweep(const motion *m, ft_vec start, ft_vec end, int duck) {
  return ft_trace_player(m->scene, start, end, duck, m->nearby);
}

static const float step_height = 18.0f, walkable = 0.7f;
static const float half_gravity = 0.5f * 800.0f * CTF_DT;

static ft_hit vertical(const motion *m, const ft_body *body, float height) {
  ft_vec end = body->pos;
  end.z += height;
  return sweep(m, body->pos, end, body->duck);
}

static float horizontal_sq(ft_vec v) { return v.x * v.x + v.y * v.y; }

/* Project onto a plane that doesn't drive us into any other contact. If
   neither of two planes works, slide along the crease between them. */
static ft_vec slide_velocity(ft_vec velocity, const ft_vec *planes, int count) {
  for (int i = 0; i < count; ++i) {
    ft_vec n = planes[i];
    ft_vec out = sub(velocity, scale(n, dot(velocity, n)));
    float residual = dot(out, n);
    if (residual < 0)
      out = sub(out, scale(n, residual));
    int j;
    for (j = 0; j < count; ++j)
      if (j != i && dot(out, planes[j]) < 0)
        break;
    if (j == count)
      return out;
  }
  if (count == 2) {
    ft_vec line = unit(cross(planes[0], planes[1]));
    return scale(line, dot(line, velocity));
  }
  return (ft_vec){0};
}

/* Returns whether the direct route was blocked, including partial slides. */
static int slide(const motion *m, ft_body *body) {
  ft_vec initial = body->vel, incoming = initial, planes[4];
  float remaining = CTF_DT;
  int count = 0;
  for (int bump = 0; bump < 4; ++bump) {
    if (dot(body->vel, body->vel) == 0)
      return bump != 0;
    ft_vec end = add(body->pos, scale(body->vel, remaining));
    ft_hit hit = sweep(m, body->pos, end, body->duck);
    if (hit.allsolid) {
      body->vel = (ft_vec){0};
      return 1;
    }
    if (hit.fraction > 0) {
      body->pos = hit.end;
      incoming = body->vel;
      count = 0;
    }
    if (hit.fraction == 1)
      return bump != 0;
    remaining -= remaining * hit.fraction;
    planes[count++] = hit.normal;
    body->vel = slide_velocity(incoming, planes, count);
    if (dot(body->vel, initial) <= 0) {
      body->vel = (ft_vec){0};
      return 1;
    }
  }
  return 1;
}

static void walk(const motion *m, ft_body *body) {
  ft_body raised = *body;
  if (!slide(m, body))
    return;
  ft_vec start = raised.pos;
  ft_hit up = vertical(m, &raised, step_height + DIST_EPSILON);
  if (up.startsolid || up.fraction == 0)
    return;
  raised.pos = up.end;
  slide(m, &raised);
  ft_hit floor = vertical(m, &raised, -step_height - DIST_EPSILON);
  if (floor.startsolid || floor.normal.z < walkable)
    return;
  if (horizontal_sq(sub(floor.end, start)) > horizontal_sq(sub(body->pos, start))) {
    body->pos = floor.end;
    body->vel = raised.vel;
  }
}

static void ground_check(const motion *m, ft_body *body) {
  int walking = body->ground;
  body->ground = 0;
  if (!walking && body->vel.z > 0)
    return;
  ft_hit floor = vertical(m, body, walking ? -step_height - 2 : -2);
  if (floor.startsolid || floor.normal.z < walkable)
    return;
  body->pos = floor.end;
  body->ground = 1;
  body->air_jump = 0;
  body->vel.z = 0;
}

static void accelerate(ft_body *body, ft_vec dir, float wish, float speed) {
  if (body->ground) {
    body->vel.z = 0;
    float current = sqrtf(horizontal_sq(body->vel));
    float loss = fmaxf(current, 100) * 4 * CTF_DT;
    if (current > 0)
      body->vel = scale(body->vel, fmaxf(0, current - loss) / current);
  }
  /* Air acceleration limits only the desired component along the wish
     direction. The gain still uses the full class-capped wish speed. */
  float target = body->ground ? wish : fminf(wish, 30);
  float need = target - dot(body->vel, dir);
  if (need > 0)
    body->vel = add(body->vel, scale(dir, fminf(need, 10 * wish * CTF_DT)));
  if (body->ground) {
    float current = sqrtf(horizontal_sq(body->vel));
    if (current > speed)
      body->vel = scale(body->vel, speed / current);
  }
}

void ft_move(const ft_collision *scene, ft_body *body, const ctf_cmd_v1 *cmd, uint32_t pressed, float speed,
             int can_double_jump) {
  ft_move_cached(scene, body, cmd, pressed, speed, can_double_jump, NULL);
}

void ft_move_cached(const ft_collision *scene, ft_body *body, const ctf_cmd_v1 *cmd, uint32_t pressed,
                    float speed, int can_double_jump, ft_nearby *nearby) {
  if (!scene || !body || !cmd || !isfinite(speed) || speed < 0 || !isfinite(cmd->angles[1]) ||
      !isfinite(cmd->move[0]) || !isfinite(cmd->move[1]) || !finite_vec(body->pos) || !finite_vec(body->vel))
    return;
  motion context = {scene, nearby};
  const motion *m = &context;
  if (cmd->buttons & CTF_DUCK)
    body->duck = 1;
  else if (body->duck && !sweep(m, body->pos, body->pos, 0).startsolid)
    body->duck = 0;

  if (!body->ground && body->vel.z == 0)
    ground_check(m, body);
  /* Pitch is positive down, but the walk basis is projected onto XY. */
  float yaw = cmd->angles[1] * (3.14159265358979323846f / 180.0f);
  float x = cosf(yaw), y = sinf(yaw);
  ft_vec wish = {x * cmd->move[0] + y * cmd->move[1], y * cmd->move[0] - x * cmd->move[1], 0};
  float magnitude = sqrtf(horizontal_sq(wish));
  ft_vec dir = magnitude > 0 ? scale(wish, 1.0f / magnitude) : (ft_vec){0};
  float desired = fminf(magnitude, speed);
  if (body->duck && body->ground)
    desired /= 3;

  if (pressed & CTF_JUMP) {
    if (body->ground && !body->duck) {
      body->ground = 0;
      body->vel.z = 289;
    } else if (!body->ground && can_double_jump && !body->air_jump) {
      /* Scout air dash replaces horizontal momentum with the new wish. */
      body->vel = scale(dir, desired);
      body->vel.z = 268.3281573f;
      body->air_jump = 1;
    }
  }
  if (!body->ground)
    body->vel.z = fmaxf(-3500, body->vel.z - half_gravity);
  accelerate(body, dir, desired, speed);
  if (nearby && body->ground && body->vel.z == 0 && dot(body->vel, body->vel) > 0) {
    ft_vec to = add(body->pos, scale(body->vel, CTF_DT));
    if (ft_flat_walk(scene, body->pos, to, body->duck, nearby)) {
      body->pos = to;
      body->air_jump = 0;
      body->vel.z = 0;
      return;
    }
  }
  if (body->ground)
    walk(m, body);
  else
    slide(m, body);
  ground_check(m, body);
  if (!body->ground)
    body->vel.z = fmaxf(-3500, body->vel.z - half_gravity);
}
