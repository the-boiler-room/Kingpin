/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_wheels.h: World-space radial item respawn cooldown wheels.
 */
#ifndef GL_WHEELS_H
#define GL_WHEELS_H

void	WHL_SetWorldWheels (const rworldwheel_t *wheels, int count);
void	WHL_Draw (void);

#endif	/* GL_WHEELS_H */
