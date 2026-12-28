#include "pixbuf.h"

#include <cairo/cairo.h>
#include <gio/gunixoutputstream.h>

#include "paint.h"

GdkPixbuf *pixbuf_get_from_state(struct swappy_state *state) {
  struct swappy_point min, max;
  paint_get_last_crop(&min, &max, state);
  guint width = max.x - min.x;
  guint height = max.y - min.y;
  GdkPixbuf *pixbuf = gdk_pixbuf_get_from_surface(state->rendering_surface,
                                                  min.x, min.y, width, height);

  return pixbuf;
}

// Name of the format to write for this path, from its extension. PNG when there
// is no extension, or when the format can't be written. ICO is skipped: it is
// limited to 256x256 pixels.
static char *format_from_path(const char *path) {
  char *basename = g_path_get_basename(path);
  const char *extension = strrchr(basename, '.');
  char *found = NULL;
  GSList *formats = gdk_pixbuf_get_formats();

  for (GSList *l = formats; extension && !found && l; l = l->next) {
    GdkPixbufFormat *format = l->data;
    char *name = gdk_pixbuf_format_get_name(format);

    if (gdk_pixbuf_format_is_writable(format) && g_strcmp0(name, "ico") != 0) {
      char **extensions = gdk_pixbuf_format_get_extensions(format);
      for (char **e = extensions; *e && !found; e++) {
        if (g_ascii_strcasecmp(*e, extension + 1) == 0) {
          found = g_strdup(name);
        }
      }
      g_strfreev(extensions);
    }
    g_free(name);
  }

  g_slist_free(formats);
  g_free(basename);
  return found ? found : g_strdup("png");
}

// JPEG has no transparency, and some savers turn an image with an alpha channel
// into a grayscale one: draw it over white instead.
static GdkPixbuf *flatten(GdkPixbuf *pixbuf) {
  int width = gdk_pixbuf_get_width(pixbuf);
  int height = gdk_pixbuf_get_height(pixbuf);
  GdkPixbuf *flat = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, width, height);

  if (flat) {
    gdk_pixbuf_fill(flat, 0xffffffff);
    gdk_pixbuf_composite(pixbuf, flat, 0, 0, width, height, 0, 0, 1, 1,
                         GDK_INTERP_NEAREST, 255);
  }
  return flat;
}

static void write_file(GdkPixbuf *pixbuf, char *path) {
  GError *error = NULL;
  char *format = format_from_path(path);
  GdkPixbuf *flat = g_strcmp0(format, "jpeg") == 0 ? flatten(pixbuf) : NULL;

  gdk_pixbuf_savev(flat ? flat : pixbuf, path, format, NULL, NULL, &error);

  if (error != NULL) {
    g_critical("unable to save drawing area to pixbuf: %s", error->message);
    g_error_free(error);
  }

  g_clear_object(&flat);
  g_free(format);
}

void pixbuf_save_state_to_folder(GdkPixbuf *pixbuf, char *folder,
                                 char *filename_format) {
  time_t current_time = time(NULL);
  char *c_time_string;
  char filename[255];
  char path[MAX_PATH];
  size_t bytes_formated;

  c_time_string = ctime(&current_time);
  c_time_string[strlen(c_time_string) - 1] = '\0';
  bytes_formated = strftime(filename, sizeof(filename), filename_format,
                            localtime(&current_time));
  if (!bytes_formated) {
    g_warning(
        "filename_format: %s overflows filename limit - file cannot be saved",
        filename_format);
    return;
  }

  g_snprintf(path, MAX_PATH, "%s/%s", folder, filename);
  g_info("saving surface to path: %s", path);
  write_file(pixbuf, path);
}

void pixbuf_save_to_stdout(GdkPixbuf *pixbuf) {
  GOutputStream *out;
  GError *error = NULL;

  out = g_unix_output_stream_new(STDOUT_FILENO, TRUE);

  gdk_pixbuf_save_to_stream(pixbuf, out, "png", NULL, &error, NULL);

  if (error != NULL) {
    g_warning("unable to save surface to stdout: %s", error->message);
    g_error_free(error);
    return;
  }

  g_object_unref(out);
}

GdkPixbuf *pixbuf_init_from_file(struct swappy_state *state) {
  GError *error = NULL;
  char *file =
      state->temp_file_str != NULL ? state->temp_file_str : state->file_str;
  GdkPixbuf *image = gdk_pixbuf_new_from_file(file, &error);

  if (error != NULL) {
    g_printerr("unable to load file: %s - reason: %s\n", file, error->message);
    g_error_free(error);
    return NULL;
  }

  state->original_image = image;
  return image;
}

void pixbuf_save_to_file(GdkPixbuf *pixbuf, char *file) {
  if (g_strcmp0(file, "-") == 0) {
    pixbuf_save_to_stdout(pixbuf);
  } else {
    write_file(pixbuf, file);
  }
}

void pixbuf_scale_surface_from_widget(struct swappy_state *state,
                                      GtkWidget *widget) {
  GtkAllocation *alloc = g_new(GtkAllocation, 1);
  GdkPixbuf *image = state->original_image;
  gtk_widget_get_allocation(widget, alloc);

  cairo_format_t format = CAIRO_FORMAT_ARGB32;
  gint image_width = gdk_pixbuf_get_width(image);
  gint image_height = gdk_pixbuf_get_height(image);

  cairo_surface_t *original_image_surface =
      cairo_image_surface_create(format, image_width, image_height);

  if (!original_image_surface) {
    g_error("unable to create cairo original surface from pixbuf");
    goto finish;
  } else {
    cairo_t *cr;
    cr = cairo_create(original_image_surface);
    gdk_cairo_set_source_pixbuf(cr, image, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
  }

  cairo_surface_t *rendering_surface =
      cairo_image_surface_create(format, image_width, image_height);

  if (!rendering_surface) {
    g_error("unable to create rendering surface");
    goto finish;
  }

  g_info("size of area to render: %ux%u", alloc->width, alloc->height);

finish:
  if (state->original_image_surface) {
    cairo_surface_destroy(state->original_image_surface);
    state->original_image_surface = NULL;
  }
  state->original_image_surface = original_image_surface;

  if (state->rendering_surface) {
    cairo_surface_destroy(state->rendering_surface);
    state->rendering_surface = NULL;
  }
  state->rendering_surface = rendering_surface;

  g_free(alloc);
}

void pixbuf_free(struct swappy_state *state) {
  if (G_IS_OBJECT(state->original_image)) {
    g_object_unref(state->original_image);
  }
}
