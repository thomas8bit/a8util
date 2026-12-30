
/*
 * a8util-obj2asm.c
 *
 * OBJ -> six optimized Atari vector views.
 *
 * Classification:
 *   +Z = front, -Z = back
 *   +Y = top,   -Y = bottom
 *   -X = left,  +X = right
 *
 * A face can belong to multiple views.
 *
 * Edges are deduplicated per view.
 * No edge is removed merely because it is shared.
 *
 * Output format:
 *   .byte 0
 *   .byte X,Y,Z       ; move
 *   .byte 1
 *   .byte X,Y,Z       ; draw
 *
 * End of each view:
 *   .byte $80
 *   .byte $00,$00,$00
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#define LINE_SIZE 8192
#define VIEW_COUNT 6

enum {
    FRONT, BACK, TOP, BOTTOM, LEFT, RIGHT
};


static const char *view_names[VIEW_COUNT] = {
    "front",
    "back",
    "top",
    "bottom",
    "left",
    "right"
};

typedef struct {
    double x, y, z;
} Coord;

typedef struct {
    unsigned char x, y, z;
} Point;

typedef struct {
    Point a, b;
    int used;
} Edge;

typedef struct {
    Edge *data;
    size_t count;
    size_t capacity;
} EdgeList;

static Coord *vertices;
static Coord *normals;
static size_t vertex_count;
static size_t normal_count;

static EdgeList views[VIEW_COUNT];


static const char *object_name = "object";

static int laser_override = 0;
static Coord laser_position;


/* -------------------------------------------------------
   Original Atari coordinate conversion
   ------------------------------------------------------- */

static Point convert_coord(Coord c)
{
    Point p;

    p.x = (unsigned char)(
        (((int)(256.0 * c.x)) >> 4) & 0xff);

    p.y = (unsigned char)(
        (((int)(256.0 * c.y)) >> 4) & 0xff);

    p.z = (unsigned char)(
        (((int)(256.0 * c.z)) >> 4) & 0xff);

    return p;
}

static int same_point(Point a, Point b)
{
    return a.x == b.x &&
           a.y == b.y &&
           a.z == b.z;
}

static int point_compare(Point a, Point b)
{
    if (a.x != b.x) return a.x < b.x ? -1 : 1;
    if (a.y != b.y) return a.y < b.y ? -1 : 1;
    if (a.z != b.z) return a.z < b.z ? -1 : 1;

    return 0;
}


/* -------------------------------------------------------
   Command-line and object-name handling
   ------------------------------------------------------- */

static int valid_object_name(const char *name)
{
    const unsigned char *p = (const unsigned char *)name;

    if (!(*p == '_' || (*p >= 'A' && *p <= 'Z') ||
          (*p >= 'a' && *p <= 'z')))
        return 0;

    for (p++; *p; p++) {
        if (!(*p == '_' ||
              (*p >= 'A' && *p <= 'Z') ||
              (*p >= 'a' && *p <= 'z') ||
              (*p >= '0' && *p <= '9')))
            return 0;
    }

    return 1;
}

static void usage(const char *program)
{
    fprintf(stderr,
        "Usage: %s [-n object_name] [-l x,y,z] [input.obj]\n"
        "\n"
        "  -n name    Object name (default: object)\n"
        "  -l x,y,z   Explicit laser position in OBJ coordinates\n",
        program);
}

static int parse_laser(const char *arg)
{
    char extra;

    if (sscanf(arg, "%lf,%lf,%lf%c",
               &laser_position.x,
               &laser_position.y,
               &laser_position.z,
               &extra) != 3)
        return 0;

    laser_override = 1;
    return 1;
}

/* -------------------------------------------------------
   Determine automatic laser position.

   Positive Z is the front of the spaceship.

   If several vertices share the maximum Z coordinate,
   use their average position.
   ------------------------------------------------------- */

static Coord calculate_laser_position(void)
{
    Coord result = {0, 0, 0};

    double max_z = -1.0e100;
    double sum_x = 0;
    double sum_y = 0;
    double sum_z = 0;

    size_t i;
    size_t count = 0;

    if (vertex_count == 0)
        return result;

    for (i = 0; i < vertex_count; i++) {
        if (vertices[i].z > max_z)
            max_z = vertices[i].z;
    }

    /*
       Average all vertices at the frontmost Z.
       Small tolerance handles floating-point rounding
       in OBJ files.
    */

    for (i = 0; i < vertex_count; i++) {
        if (fabs(vertices[i].z - max_z) < 0.000001) {
            sum_x += vertices[i].x;
            sum_y += vertices[i].y;
            sum_z += vertices[i].z;
            count++;
        }
    }

    if (count != 0) {
        result.x = sum_x / count;
        result.y = sum_y / count;
        result.z = sum_z / count;
    }

    return result;
}

/* -------------------------------------------------------
   Print object lookup table
   ------------------------------------------------------- */

static void print_object_table(void)
{
    Point laser;

    if (laser_override)
        laser = convert_coord(laser_position);
    else
        laser = convert_coord(calculate_laser_position());

    printf("\n%s\n", object_name);

    printf("        .word %s_front\n", object_name);
    printf("        .word %s_back\n", object_name);
    printf("        .word %s_top\n", object_name);
    printf("        .word %s_bottom\n", object_name);
    printf("        .word %s_left\n", object_name);
    printf("        .word %s_right\n", object_name);

    printf("        .byte $00\n");

    printf("        .byte $%2.2X, $%2.2X, $%2.2X"
           " ; laser position\n",
           laser.x, laser.y, laser.z);
    printf("        .byte $80\n");
    printf("        .byte $00, $00, $00\n");
}


/* -------------------------------------------------------
   Memory allocation
   ------------------------------------------------------- */

static void *checked_realloc(void *ptr, size_t size)
{
    void *p = realloc(ptr, size);

    if (!p) {
        fprintf(stderr, "Out of memory.\n");
        exit(1);
    }

    return p;
}

static void add_coord(Coord **array, size_t *count,
                      double x, double y, double z)
{
    *array = checked_realloc(
        *array, (*count + 1) * sizeof(Coord));

    (*array)[*count].x = x;
    (*array)[*count].y = y;
    (*array)[*count].z = z;

    (*count)++;
}


/* -------------------------------------------------------
   Edge handling

   Edges are undirected. A->B and B->A are identical.
   ------------------------------------------------------- */

static int same_edge(Edge *e, Point a, Point b)
{
    return
        (same_point(e->a, a) && same_point(e->b, b)) ||
        (same_point(e->a, b) && same_point(e->b, a));
}

static void add_edge(int view, Point a, Point b)
{
    EdgeList *list = &views[view];
    size_t i;

    if (same_point(a, b))
        return;

    /* Avoid duplicate drawing operations. */

    for (i = 0; i < list->count; i++) {
        if (same_edge(&list->data[i], a, b))
            return;
    }

    if (list->count == list->capacity) {
        list->capacity = list->capacity ?
                         list->capacity * 2 : 32;

        list->data = checked_realloc(
            list->data,
            list->capacity * sizeof(Edge));
    }

    /*
       Store edges in canonical endpoint order.
    */

    if (point_compare(a, b) > 0) {
        Point tmp = a;
        a = b;
        b = tmp;
    }

    list->data[list->count].a = a;
    list->data[list->count].b = b;
    list->data[list->count].used = 0;

    list->count++;
}

/* -------------------------------------------------------
   Face classification

   A face is included in every direction for which
   its normal has a positive component.

   A zero component does not qualify.
   ------------------------------------------------------- */

static void classify_face(
    Coord normal,
    Point *points,
    size_t count)
{
    int selected[VIEW_COUNT] = {0};
    size_t i;

    selected[FRONT]  = normal.z < 0;
    selected[BACK]   = normal.z > 0;
    selected[TOP]    = normal.y < 0;
    selected[BOTTOM] = normal.y > 0;
    selected[LEFT]   = normal.x < 0;
    selected[RIGHT]  = normal.x > 0;
    
    /*
       Every polygon edge is retained.
       The last edge closes the polygon.
    */

    for (i = 0; i < count; i++) {
        Point a = points[i];
        Point b = points[(i + 1) % count];

        int v;

        for (v = 0; v < VIEW_COUNT; v++) {
            if (selected[v])
                add_edge(v, a, b);
        }
    }
}

/* -------------------------------------------------------
   OBJ index handling
   ------------------------------------------------------- */

static int resolve_index(long index, size_t count)
{
    long result;

    if (index == 0)
        return -1;

    result = index > 0 ?
             index - 1 :
             (long)count + index;

    if (result < 0 || (size_t)result >= count)
        return -1;

    return (int)result;
}

/* -------------------------------------------------------
   Parse face element:
      v//vn
      v/vt/vn
      v/vt

   Texture coordinates are ignored.
   ------------------------------------------------------- */

static int parse_face_element(
    char *token, int *vi, int *ni)
{
    char *p;
    char *end;
    long v, n;

    v = strtol(token, &end, 10);

    if (end == token)
        return 0;

    *vi = resolve_index(v, vertex_count);

    if (*vi < 0)
        return 0;

    if (*end != '/')
        return 0;

    p = end + 1;

    if (*p != '/') {
        while (*p && *p != '/')
            p++;
    }

    if (*p != '/') {
        /* No normal index. */
        *ni = -1;
        return 1;
    }

    p++;

    if (!*p) {
        *ni = -1;
        return 1;
    }

    n = strtol(p, &end, 10);

    if (end == p)
        return 0;

    *ni = resolve_index(n, normal_count);

    return *ni >= 0;
}

/* -------------------------------------------------------
   Process OBJ face
   ------------------------------------------------------- */

static void process_face(char *line)
{
    int *indices = NULL;
    int normal_index = -1;
    size_t count = 0;
    size_t capacity = 0;

    char *token;

    token = strtok(line, " \t\r\n");

    while (token) {
        int vi, ni;

        if (token[0] == '#')
            break;

        if (!parse_face_element(token, &vi, &ni)) {
            fprintf(stderr,
                    "Invalid face element: %s\n", token);
            free(indices);
            return;
        }

        if (normal_index < 0)
            normal_index = ni;

        /*
           This converter expects one flat normal per face.
        */

        if (ni >= 0 && normal_index >= 0 &&
            ni != normal_index) {
            fprintf(stderr,
                    "Warning: face has differing vertex normals; "
                    "using first normal.\n");
        }

        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 8;

            indices = checked_realloc(
                indices, capacity * sizeof(int));
        }

        indices[count++] = vi;

        token = strtok(NULL, " \t\r\n");
    }

    if (count < 3 || normal_index < 0) {
        fprintf(stderr,
                "Warning: face skipped (missing normal or vertices).\n");
        free(indices);
        return;
    }

    {
        Point *points;
        size_t i;

        points = malloc(count * sizeof(Point));

        if (!points) {
            fprintf(stderr, "Out of memory.\n");
            exit(1);
        }

        for (i = 0; i < count; i++)
            points[i] = convert_coord(vertices[indices[i]]);

        classify_face(normals[normal_index], points, count);

        free(points);
    }

    free(indices);
}

/* -------------------------------------------------------
   Graph traversal

   Follow unused connected edges to create continuous
   drawing sequences.

   This greedy traversal reduces cursor moves by chaining
   edges whenever possible.
   ------------------------------------------------------- */

static int find_next_edge(
    EdgeList *list, Point current, Point *next)
{
    size_t i;

    for (i = 0; i < list->count; i++) {
        Edge *e = &list->data[i];

        if (e->used)
            continue;

        if (same_point(e->a, current)) {
            e->used = 1;
            *next = e->b;
            return 1;
        }

        if (same_point(e->b, current)) {
            e->used = 1;
            *next = e->a;
            return 1;
        }
    }

    return 0;
}

static void print_point(Point p)
{
    printf("        .byte $%2.2X, $%2.2X, $%2.2X\n",
           p.x, p.y, p.z);
}

static void print_view(int view)
{
    EdgeList *list = &views[view];
    size_t i;

    printf("\n%s_%s\n", object_name, view_names[view]);

    /*
       Reset all edge states.
    */

    for (i = 0; i < list->count; i++)
        list->data[i].used = 0;

    /*
       Prefer starting at endpoints of open paths.
       This reduces the number of cursor moves compared
       with always starting at an arbitrary edge.
    */

    for (;;) {
        int found = 0;
        Point start = {0, 0, 0};

        size_t j;

        for (j = 0; j < list->count; j++) {
            Edge *e = &list->data[j];

            if (!e->used) {
                start = e->a;
                found = 1;
                break;
            }
        }

        if (!found)
            break;

        /*
           Start a new drawing sequence.
        */

        printf("        .byte $00\n");
        print_point(start);

        {
            Point current = start;
            Point next;

            while (find_next_edge(list, current, &next)) {
                printf("        .byte $01\n");
                print_point(next);

                current = next;
            }
        }
    }

    /*
       End of view.
    */

    printf("        .byte $80\n");
    printf("        .byte $00, $00, $00\n");
}

/* -------------------------------------------------------
   Main
   ------------------------------------------------------- */

int main(int argc, char **argv)
{
    FILE *source = stdin;
    char line[LINE_SIZE];
    char command[16];

    int i;
    int input_given = 0;

    for (i = 1; i < argc; i++) {

        if (strcmp(argv[i], "-n") == 0) {

            if (++i >= argc) {
                usage(argv[0]);
                return 1;
            }

            if (!valid_object_name(argv[i])) {
                fprintf(stderr, "Invalid object name: %s\n", argv[i]);
                return 1;
            }

            object_name = argv[i];
        }

        else if (strcmp(argv[i], "-l") == 0) {

            if (++i >= argc || !parse_laser(argv[i])) {
                fprintf(stderr,
                        "Invalid laser position. Use -l x,y,z\n");
                return 1;
            }
        }

        else if (argv[i][0] == '-') {
            usage(argv[0]);
            return 1;
        }

        else {
            if (input_given) {
                fprintf(stderr, "Only one input file is supported.\n");
                return 1;
            }

            source = fopen(argv[i], "r");

            if (!source) {
                perror(argv[i]);
                return 1;
            }

            input_given = 1;
        }
    }

    while (fgets(line, sizeof(line), source)) {

        if (sscanf(line, "%15s", command) != 1)
            continue;

        if (strcmp(command, "v") == 0) {
            Coord c;

            if (sscanf(line + 1, "%lf %lf %lf",
                       &c.x, &c.y, &c.z) == 3)
                add_coord(&vertices, &vertex_count,
                          c.x, c.y, c.z);
        }

        else if (strcmp(command, "vn") == 0) {
            Coord n;

            if (sscanf(line + 2, "%lf %lf %lf",
                       &n.x, &n.y, &n.z) == 3) {
                add_coord(&normals, &normal_count,
                          n.x, n.y, n.z);
            }
        }

        else if (strcmp(command, "f") == 0) {
            char *p = line;

            while (*p && *p != ' ' && *p != '\t')
                p++;

            while (*p == ' ' || *p == '\t')
                p++;

            process_face(p);
        }
    }

    if (source != stdin)
        fclose(source);

    /*
       Output all six views.
    */


    for (i = 0; i < VIEW_COUNT; i++)
        print_view(i);
    
    /* Print object lookup table and laser position. */

    print_object_table();
    /*
       Cleanup.
    */

    for (i = 0; i < VIEW_COUNT; i++)
        free(views[i].data);

    free(vertices);
    free(normals);

    return 0;
}
