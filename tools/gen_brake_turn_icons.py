# Auto-generate display/main/brake_turn_icons.h

brake_grid = [
    '                      ', # 0
    '   ##    ######    ## ', # 1
    '  ###   ##    ##  ### ', # 2
    ' ####  ##  ##  ## ####', # 3
    ' ####  ##  ##  ## ####', # 4
    ' ####  ##  ##  ## ####', # 5
    ' ####  ##  ##  ## ####', # 6
    ' ####  ##      ## ####', # 7
    ' ####  ##  ##  ## ####', # 8
    ' ####  ##  ##  ## ####', # 9
    ' ####  ##      ## ####', # 10
    '  ###   ##    ##  ### ', # 11
    '   ##    ######    ## ', # 12
    '                      ', # 13
]

turn_l_1 = [
    '                          ', # 0
    '                          ', # 1
    '      ##                  ', # 2
    '    ####                  ', # 3
    '  ####                    ', # 4
    ' ####                     ', # 5
    '####                      ', # 6
    ' ####                     ', # 7
    '  ####                    ', # 8
    '    ####                  ', # 9
    '      ##                  ', # 10
    '                          ', # 11
    '                          ', # 12
    '                          ', # 13
]

turn_l_2 = [
    '                          ', # 0
    '                          ', # 1
    '      ##      ##          ', # 2
    '    ####    ####          ', # 3
    '  ####    ####            ', # 4
    ' ####    ####             ', # 5
    '####    ####              ', # 6
    ' ####    ####             ', # 7
    '  ####    ####            ', # 8
    '    ####    ####          ', # 9
    '      ##      ##          ', # 10
    '                          ', # 11
    '                          ', # 12
    '                          ', # 13
]

turn_l_3 = [
    '                          ', # 0
    '                          ', # 1
    '      ##      ##      ##  ', # 2
    '    ####    ####    ####  ', # 3
    '  ####    ####    ####    ', # 4
    ' ####    ####    ####     ', # 5
    '####    ####    ####      ', # 6
    ' ####    ####    ####     ', # 7
    '  ####    ####    ####    ', # 8
    '    ####    ####    ####  ', # 9
    '      ##      ##      ##  ', # 10
    '                          ', # 11
    '                          ', # 12
    '                          ', # 13
]

def mirror(grid):
    return [row[::-1] for row in grid]

turn_r_1 = mirror(turn_l_1)
turn_r_2 = mirror(turn_l_2)
turn_r_3 = mirror(turn_l_3)

horn_grid = [
    '                      ', # 0
    '           ##     #   ', # 1
    '          ###      #  ', # 2
    '        #####   #   # ', # 3
    '  #### #######   #  # ', # 4
    '  #### #######   #  # ', # 5
    '  #### #######   #  # ', # 6
    '  #### #######   #  # ', # 7
    '  #### #######   #  # ', # 8
    '  #### #######   #  # ', # 9
    '        #####   #   # ', # 10
    '          ###      #  ', # 11
    '           ##     #   ', # 12
    '                      ', # 13
]

underglow_grid = [
    '                      ', # 0
    '               ###    ', # 1 (handlebars)
    '       ###      #     ', # 2 (saddle, stem)
    '        #      # #    ', # 3 (seatpost, fork)
    '       # ######   #   ', # 4 (top tube from seatpost to headtube)
    '      # #    #     #  ', # 5 (seatstay, seattube, downtube, fork)
    '     #   #  #       # ', # 6
    '   ##     ##         #', # 7 (rear wheel top, BB/motor)
    '  #  #    ##       ## ', # 8 (rear wheel, front wheel top)
    '  #  #            #  #', # 9 (rear wheel, front wheel)
    '   ##  #########  #  #', # 10(rear bottom, NEON UNDERGLOW STRIP, front wheel)
    '        # # # #    ## ', # 11(downward ground neon wash, front bottom)
    '                      ', # 12
    '                      ', # 13
]

def make_dsc(grid, name, w, h):
    lines = [f'static const uint8_t {name}_map[] = {{']
    for r, row in enumerate(grid):
        bytes_val = []
        for c in range(w):
            ch = row[c] if c < len(row) else ' '
            bytes_val.append('0xFF' if ch == '#' else '0x00')
        lines.append('    ' + ', '.join(bytes_val) + f', // row {r}')
    lines.append('};')
    lines.append(f'static const lv_img_dsc_t {name} = {{')
    lines.append('    .header = {')
    lines.append('        .cf = LV_IMG_CF_ALPHA_8BIT,')
    lines.append('        .always_zero = 0,')
    lines.append('        .reserved = 0,')
    lines.append(f'        .w = {w},')
    lines.append(f'        .h = {h},')
    lines.append('    },')
    lines.append(f'    .data_size = {w * h},')
    lines.append(f'    .data = {name}_map,')
    lines.append('};')
    return '\n'.join(lines)

content = '''#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// ==============================================================================
// 1. Automotive Brake Icon: ISO ( ! ) with solid shoes, circle, exclamation
// Size: 22x14, LV_IMG_CF_ALPHA_8BIT
// ==============================================================================
''' + make_dsc(brake_grid, 'img_brake', 22, 14) + '''

// ==============================================================================
// 2. Left Turn Signal: 3 Progressive Dynamic Chevrons <<<
// Size: 26x14, LV_IMG_CF_ALPHA_8BIT
// ==============================================================================
''' + make_dsc(turn_l_1, 'img_turn_l_stage1', 26, 14) + '\n\n' + \
      make_dsc(turn_l_2, 'img_turn_l_stage2', 26, 14) + '\n\n' + \
      make_dsc(turn_l_3, 'img_turn_l_stage3', 26, 14) + '''

// ==============================================================================
// 3. Right Turn Signal: 3 Progressive Dynamic Chevrons >>>
// Size: 26x14, LV_IMG_CF_ALPHA_8BIT
// ==============================================================================
''' + make_dsc(turn_r_1, 'img_turn_r_stage1', 26, 14) + '\n\n' + \
      make_dsc(turn_r_2, 'img_turn_r_stage2', 26, 14) + '\n\n' + \
      make_dsc(turn_r_3, 'img_turn_r_stage3', 26, 14) + '''

// ==============================================================================
// 4. Horn / Speaker Icon: 📢 with soundwaves
// Size: 22x14, LV_IMG_CF_ALPHA_8BIT
// ==============================================================================
''' + make_dsc(horn_grid, 'img_horn', 22, 14) + '''

// ==============================================================================
// 5. Bike Frame with Neon Underglow Icon: 🚲 with neon ground wash
// Size: 22x14, LV_IMG_CF_ALPHA_8BIT
// ==============================================================================
''' + make_dsc(underglow_grid, 'img_underglow', 22, 14) + '''

#ifdef __cplusplus
}
#endif
'''

with open('display/main/brake_turn_icons.h', 'w', encoding='utf-8') as f:
    f.write(content)

print('Generated display/main/brake_turn_icons.h successfully!')
