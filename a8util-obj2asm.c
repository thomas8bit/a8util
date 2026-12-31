
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#define LINE_SIZE 8192
#define MAX_ITEMS 86

typedef struct {
    double x, y, z;
} coord_t;

typedef struct {
    unsigned char x, y, z;
} point_t;

typedef struct {
    int *v;
    size_t vertex_count;
    int normal;
} surface_t;

static coord_t   *vertex = NULL;
static coord_t   *normal = NULL;
static surface_t *surfaces = NULL;

static size_t vertex_num = 0;
static size_t normal_num = 0;

static size_t surface_num = 0;
static size_t surface_capacity = 0;


static const char *object_name = "object";

static int laser_override = 0;
static coord_t laser_position;

/* --------------------------------------------------
   Memory allocation
   -------------------------------------------------- */

static void *checked_realloc(void *ptr, size_t size)
{
    void *p = realloc(ptr, size);

    if (!p) {
        fprintf(stderr, "Out of memory.\n");
        exit(1);
    }

    return p;
}

static void add_coord(
    coord_t **array,
    size_t *count,
    coord_t c)
{
    *array = checked_realloc(
        *array, (*count + 1) * sizeof(coord_t));

    (*array)[*count] = c;
    (*count)++;
}

/* --------------------------------------------------
   Original coordinate conversion

   Keep exactly the conversion used by main.
   -------------------------------------------------- */

static point_t convert_coord(coord_t c)
{
    point_t p;

    p.x = (unsigned char)(
        (((int)(256.0 * c.x)) >> 4) & 0xff);

    p.y = (unsigned char)(
        (((int)(256.0 * c.y)) >> 4) & 0xff);

    p.z = (unsigned char)(
        (((int)(256.0 * c.z)) >> 4) & 0xff);

    return p;
}

/* Original normal scaling: factor 2 */

static point_t convert_normal(coord_t c)
{
    c.x *= 2.0;
    c.y *= 2.0;
    c.z *= 2.0;

    return convert_coord(c);
}

static int same_point(point_t a, point_t b)
{
    return a.x == b.x &&
           a.y == b.y &&
           a.z == b.z;
}

/* --------------------------------------------------
   Command line
   -------------------------------------------------- */

static int valid_object_name(const char *name)
{
    const unsigned char *p =
        (const unsigned char *)name;

    if (!(*p == '_' ||
          (*p >= 'A' && *p <= 'Z') ||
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
        "Usage: %s [-n name] [-l x,y,z] [input.obj]\n"
        "\n"
        "  -n name    Object name\n"
        "  -l x,y,z   Laser position\n",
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

/* --------------------------------------------------
   Automatic laser position

   Average vertices with maximum Z.
   -------------------------------------------------- */

static coord_t calculate_laser_position(void)
{
    coord_t result = {0, 0, 0};

    double max_z = -1.0e100;
    double sum_x = 0;
    double sum_y = 0;
    double sum_z = 0;

    size_t i, count = 0;

    for (i = 0; i < vertex_num; i++) {
        if (vertex[i].z > max_z)
            max_z = vertex[i].z;
    }

    for (i = 0; i < vertex_num; i++) {
        if (fabs(vertex[i].z - max_z) < 0.000001) {
            sum_x += vertex[i].x;
            sum_y += vertex[i].y;
            sum_z += vertex[i].z;
            count++;
        }
    }

    if (count) {
        result.x = sum_x / count;
        result.y = sum_y / count;
        result.z = sum_z / count;
    }

    return result;
}

/* --------------------------------------------------
   OBJ index handling

   Positive indices are 1-based.
   Negative indices are relative to the end.
   -------------------------------------------------- */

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

/* --------------------------------------------------
   Parse OBJ face element

   Supported:
       v//vn
       v/vt/vn
       v/vt
       v
   -------------------------------------------------- */

static int parse_face_element(
    char *token,
    int *vi,
    int *ni)
{
    char *p, *end;
    long v, n;

    v = strtol(token, &end, 10);

    if (end == token)
        return 0;

    *vi = resolve_index(v, vertex_num);

    if (*vi < 0)
        return 0;

    *ni = -1;

    if (*end != '/')
        return 1;

    p = end + 1;

    if (*p != '/') {
        while (*p && *p != '/')
            p++;
    }

    if (*p != '/')
        return 1;

    p++;

    if (!*p)
        return 1;

    n = strtol(p, &end, 10);

    if (end == p)
        return 0;

    *ni = resolve_index(n, normal_num);

    return *ni >= 0;
}

/* --------------------------------------------------
   Add triangle
   -------------------------------------------------- */

static void add_surface(
    const int *indices,
    size_t count,
    int normal_index)
{
    surface_t *s;

    if (surface_num == surface_capacity) {
        surface_capacity =
            surface_capacity ? surface_capacity * 2 : 32;

        surfaces = checked_realloc(
            surfaces,
            surface_capacity * sizeof(surface_t));
    }

    s = &surfaces[surface_num];

    s->v = malloc(count * sizeof(int));

    if (!s->v) {
        fprintf(stderr, "Out of memory.\n");
        exit(1);
    }

    memcpy(s->v, indices, count * sizeof(int));

    s->vertex_count = count;
    s->normal = normal_index;

    surface_num++;
}

/* --------------------------------------------------
   Process OBJ face

   Polygons are triangulated using a triangle fan.
   Every triangle gets its own normal reference.
   -------------------------------------------------- */

static void process_face(char *line)
{
    int *indices = NULL;
    int normal_index = -1;

    size_t count = 0;
    size_t capacity = 0;

    char *token = strtok(line, " \t\r\n");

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

        if (ni >= 0) {
            if (normal_index < 0)
                normal_index = ni;
            else if (ni != normal_index) {
                fprintf(stderr,
                    "Warning: differing vertex normals; "
                    "using first normal.\n");
            }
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
            "Warning: face skipped "
            "(missing normal or vertices).\n");

        free(indices);
        return;
    }

    add_surface(indices, count, normal_index);

    free(indices);
}

/* --------------------------------------------------
   Laser vertex

   Reuse an existing converted vertex if possible.
   Otherwise append a new vertex.
   -------------------------------------------------- */

static int get_laser_vertex(point_t laser)
{
    size_t i;

    for (i = 0; i < vertex_num; i++) {
        if (same_point(convert_coord(vertex[i]), laser))
            return (int)i;
    }

    if (vertex_num >= MAX_ITEMS) {
        fprintf(stderr,
            "Error: no space for additional laser vertex.\n");
        exit(1);
    }

    add_coord(&vertex, &vertex_num, laser_position);

    return (int)(vertex_num - 1);
}

/* --------------------------------------------------
   Output helpers
   -------------------------------------------------- */

static void print_byte(unsigned int value)
{
    printf("        .byte $%2.2X\n", value & 0xff);
}


static void print_byte_comment(unsigned int value, const char *comment)
{
    printf("        .byte $%2.2X ; %s\n",
           value & 0xff, comment);
}

/* --------------------------------------------------
   Output: obj
   -------------------------------------------------- */

static void print_object(void)
{
    printf("\n%s\n", object_name);

    printf("        .word %s_vtx\n", object_name);
    printf("        .word %s_norm\n", object_name);
    printf("        .word %s_surface\n", object_name);
    print_byte_comment((unsigned int)vertex_num, "vertex count");
    print_byte_comment((unsigned int)normal_num, "normal count");
}

/* --------------------------------------------------
   Output: object_vtx
   -------------------------------------------------- */

static void print_vertices(void)
{
    size_t i;

    printf("\n%s_vtx\n", object_name);

    for (i = 0; i < vertex_num; i++) {
        point_t p = convert_coord(vertex[i]);

        printf("        .byte $%2.2X, $%2.2X, $%2.2X ; vtx %lu\n",
               p.x, p.y, p.z,
               (unsigned long)(i + 1));
    }
}

/* --------------------------------------------------
   Output: obj_norm
   -------------------------------------------------- */

static void print_normals(void)
{
    size_t i;

    printf("\n%s_norm\n", object_name);

    for (i = 0; i < normal_num; i++) {
        point_t p = convert_normal(normal[i]);

        printf("        .byte $%2.2X, $%2.2X, $%2.2X ; normal %lu\n",
               p.x, p.y, p.z,
               (unsigned long)(i + 1));
    }
}

/* --------------------------------------------------
   Output: obj_surface

   Triangle record:

       $8A
       normal offset
       $00, vertex 1 offset
       $01, vertex 2 offset
       $01, vertex 3 offset
       $01, vertex 1 offset

   Total: 10 bytes.

   Laser move follows all surfaces.
   End marker is followed by $00.
   -------------------------------------------------- */

static void print_surfaces(int laser_index)
{
    size_t i, j;
    char comment[32];

    printf("\n%s_surface\n", object_name);

    for (i = 0; i < surface_num; i++) {
        surface_t *s = &surfaces[i];

        size_t record_length =
            2 + 2 * (s->vertex_count + 1);

        unsigned int normal_offset =
            (unsigned int)s->normal * 1;

        if (record_length > 0x7F) {
            fprintf(stderr,
                "Error: surface %lu is too large.\n",
                (unsigned long)(i + 1));
            exit(1);
        }

        /* Surface heading */

        printf("\n        ; surface %lu\n",
               (unsigned long)(i + 1));

        /* Visibility command */

        print_byte(0x80 + (unsigned int)record_length);

        /* Normal reference */

        snprintf(comment, sizeof(comment),
                 "normal %d", s->normal + 1);

        print_byte_comment(normal_offset, comment);

        /* Move to first vertex */

        print_byte(0x00);

        snprintf(comment, sizeof(comment),
                 "vtx %d", s->v[0] + 1);

        print_byte_comment(
            (unsigned int)s->v[0] * 2, comment);

        /* Draw remaining vertices */

        for (j = 1; j < s->vertex_count; j++) {
            print_byte(0x01);

            snprintf(comment, sizeof(comment),
                     "vtx %d", s->v[j] + 1);

            print_byte_comment(
                (unsigned int)s->v[j] * 2, comment);
        }

        /* Close surface */

        print_byte(0x01);

        snprintf(comment, sizeof(comment),
                 "vtx %d", s->v[0] + 1);

        print_byte_comment(
            (unsigned int)s->v[0] * 2, comment);
    }

    /* Laser position */

    printf("\n        ; laser position\n");

    print_byte(0x00);
    print_byte_comment(
        (unsigned int)laser_index * 2,
        "laser vertex");

    /* End marker */

    print_byte(0x80);
    print_byte(0x00);
}

/* --------------------------------------------------
   Main
   -------------------------------------------------- */

int main(int argc, char **argv)
{
    FILE *source = stdin;

    char line[LINE_SIZE];
    char command[16];

    int i;
    int input_given = 0;

    point_t laser;
    int laser_index;

    /* Command-line arguments */

    for (i = 1; i < argc; i++) {

        if (strcmp(argv[i], "-n") == 0) {

            if (++i >= argc) {
                usage(argv[0]);
                return 1;
            }

            if (!valid_object_name(argv[i])) {
                fprintf(stderr,
                    "Invalid object name: %s\n", argv[i]);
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
                fprintf(stderr,
                    "Only one input file is supported.\n");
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

    /* Read OBJ */

    while (fgets(line, sizeof(line), source)) {

        if (sscanf(line, "%15s", command) != 1)
            continue;

        if (strcmp(command, "v") == 0) {
            coord_t c;

            if (sscanf(line + 1, "%lf %lf %lf",
                       &c.x, &c.y, &c.z) == 3)
                add_coord(&vertex, &vertex_num, c);
        }

        else if (strcmp(command, "vn") == 0) {
            coord_t n;

            if (sscanf(line + 2, "%lf %lf %lf",
                       &n.x, &n.y, &n.z) == 3)
                add_coord(&normal, &normal_num, n);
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

    /* Determine laser position */

    if (!laser_override)
        laser_position = calculate_laser_position();

    laser = convert_coord(laser_position);

    /* Add or reuse laser vertex */

    laser_index = get_laser_vertex(laser);

    /* Validate byte offsets and counts */

    if (vertex_num > MAX_ITEMS ||
        normal_num > MAX_ITEMS) {
        fprintf(stderr,
            "Error: maximum 86 vertices and normals supported.\n");
        goto error;
    }

    /* Output all four sections */

    print_object();
    print_vertices();
    print_normals();
    print_surfaces(laser_index);

    free(vertex);
    free(normal);
    for (size_t i = 0; i < surface_num; i++)
        free(surfaces[i].v);
    free(surfaces);

    return 0;

error:
    free(vertex);
    free(normal);
    for (size_t i = 0; i < surface_num; i++)
        free(surfaces[i].v);
    free(surfaces);

    return 1;
}
