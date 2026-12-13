/* den_wheel_bar.c — the columns that changed, and no others.
 */
#include "den_wheel_bar.h"

static uint16_t *row_pointer(den_wheel_bar *bar, uint16_t row)
{
    return bar->canvas + ((uint32_t)row * (uint32_t)bar->stride);
}

static void paint(den_wheel_bar *bar, uint16_t from, uint16_t to, uint16_t colour)
{
    uint16_t row;
    uint16_t column;

    if (from >= to)
    {
        return;
    }
    for (row = bar->row0; row < (uint16_t)(bar->row0 + bar->rows); row++)
    {
        uint16_t *line = row_pointer(bar, row);

        for (column = from; column < to; column++)
        {
            line[column] = colour;
        }
    }
    bar->columns += (uint32_t)(to - from);
}

static uint16_t centre_column(const den_wheel_bar *bar)
{
    return (uint16_t)(bar->width / 2u);
}

/* The bar grows from the centre outwards, so its maximum length is the shorter
 * half of the canvas. Clamping rather than dividing by a computed maximum keeps
 * this free of a divide (§1.2: a divide on this chip is a library call). */
static uint16_t clamp_extent(const den_wheel_bar *bar, int32_t delta)
{
    int32_t magnitude;
    int32_t limit = (int32_t)(bar->width / 2u);

    if (delta < 0)
    {
        if (delta < -limit)
        {
            return (uint16_t)limit;
        }
        magnitude = -delta;
    }
    else
    {
        magnitude = delta;
    }

    if (magnitude > limit)
    {
        magnitude = limit;
    }
    return (uint16_t)magnitude;
}

den_err den_wheel_bar_init(den_wheel_bar *bar, uint16_t *canvas,
                           uint16_t width, uint16_t height,
                           uint16_t stride, uint16_t ink, uint16_t paper)
{
    if ((bar == 0) || (canvas == 0) || (width == 0u) || (height == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (stride < width)
    {
        return DEN_ERR_ARGUMENT;
    }
    bar->canvas = canvas;
    bar->width = width;
    bar->height = height;
    bar->stride = stride;
    bar->ink = ink;
    bar->paper = paper;
    bar->extent = 0u;
    bar->columns = 0u;
    bar->updates = 0u;
    bar->side = 0;

    /* A third of the canvas, centred. This is a diagnostic band and not a
     * layout: §5 owns every measurement a person will see. */
    bar->rows = (uint16_t)(height / 3u);
    if (bar->rows == 0u)
    {
        bar->rows = 1u;
    }
    /* Signed arithmetic on purpose: rows is height/3, so the difference is never
     * negative, and an unsigned divisor here makes the whole expression unsigned
     * — which arm-elf-eabi-gcc refuses under -Wsign-conversion even though clang
     * accepts it. The host build is not the build that decides (§13.11). */
    bar->row0 = (uint16_t)(((int)height - (int)bar->rows) / 2);
    return DEN_OK;
}

den_err den_wheel_bar_band(den_wheel_bar *bar, uint16_t row0, uint16_t rows)
{
    if ((bar == 0) || (bar->canvas == 0))
    {
        return DEN_ERR_STATE;
    }
    if ((rows == 0u) || ((uint32_t)row0 + (uint32_t)rows > (uint32_t)bar->height))
    {
        return DEN_ERR_ARGUMENT;
    }
    bar->row0 = row0;
    bar->rows = rows;
    return DEN_OK;
}

den_err den_wheel_bar_update(den_wheel_bar *bar, int32_t delta)
{
    uint16_t extent;
    uint16_t centre;
    int8_t side;

    if ((bar == 0) || (bar->canvas == 0))
    {
        return DEN_ERR_STATE;
    }

    /* Everything below runs only once there is a bar to draw: computing an
     * extent from a NULL bar is how this function used to segfault, and the
     * suite found it. */
    extent = clamp_extent(bar, delta);
    centre = centre_column(bar);
    side = (delta == 0) ? 0 : ((delta > 0) ? 1 : -1);
    bar->updates++;

    if (side != bar->side)
    {
        /* A reversal rubs out the old side before the new one grows. It is the
         * one update that paints more than the columns it adds, and the suite
         * counts it rather than explaining it away. A delta of zero is a
         * reversal into nothing, which is the same rub-out. */
        if (bar->side > 0)
        {
            paint(bar, centre, (uint16_t)(centre + bar->extent), bar->paper);
        }
        else if (bar->side < 0)
        {
            paint(bar, (uint16_t)(centre - bar->extent), centre, bar->paper);
        }
        bar->extent = 0u;
    }

    if (side == 0)
    {
        bar->side = 0;
        bar->extent = 0u;
        return DEN_OK;
    }

    if (extent >= bar->extent)
    {
        /* Growing: paint only the columns that were not there. One event, one
         * column, which is the property the suite asserts. */
        if (side > 0)
        {
            paint(bar, (uint16_t)(centre + bar->extent),
                  (uint16_t)(centre + extent), bar->ink);
        }
        else
        {
            paint(bar, (uint16_t)(centre - extent),
                  (uint16_t)(centre - bar->extent), bar->ink);
        }
    }
    else
    {
        /* Shrinking: rub out only the columns that went away. */
        if (side > 0)
        {
            paint(bar, (uint16_t)(centre + extent),
                  (uint16_t)(centre + bar->extent), bar->paper);
        }
        else
        {
            paint(bar, (uint16_t)(centre - bar->extent),
                  (uint16_t)(centre - extent), bar->paper);
        }
    }

    bar->extent = extent;
    bar->side = side;
    return DEN_OK;
}

uint32_t den_wheel_bar_columns(const den_wheel_bar *bar)
{
    return (bar == 0) ? 0u : bar->columns;
}

uint32_t den_wheel_bar_updates(const den_wheel_bar *bar)
{
    return (bar == 0) ? 0u : bar->updates;
}
