/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

struct sfx_s;

void S_Init (void);
void S_Shutdown (void);

// if origin is NULL, the sound will be dynamically sourced from the entity
void S_StartSound (vec3_t origin, int entnum, int entchannel, struct sfx_s *sfx, float fvol,  float attenuation, float timeofs);
void S_StartLocalSound (char *s);
// the view weapon's animation events on time (snd_setplay.c)
void		S_EventClockSample (void);
qboolean	S_EventLead (float *lead_ms);
double		S_EventSample (double T);
int			S_EventPainted (void);
void		S_EventDrift (void);
int			S_StartEventAt (struct sfx_s *sfx, float fvol, int begin, double T, int obs, const char *kind, int shift);
int			S_CancelEvent (int tag);
void S_StartWorldSound (vec3_t origin, struct sfx_s *sfx, float fvol);	// a casing impact, from the world at origin, on the mixer's clock without moving the start drift
qboolean CL_AnimMuted (const char *sound);								// cl_anim.c
void S_SetRegisterClientSounds (void);										// snd_setplay.c

void S_RawSamples (int samples, int rate, int width, int channels, byte *data);

void S_StopAllSounds(void);
void S_Update (vec3_t origin, vec3_t v_forward, vec3_t v_right, vec3_t v_up);

void S_Activate (qboolean active);

void S_BeginRegistration (void);
struct sfx_s *S_RegisterSound (char *sample);
void S_EndRegistration (void);

struct sfx_s *S_FindName (char *name, qboolean create);
struct sfx_s *S_ScaleSfx (struct sfx_s *sfx, float scale);	// pitch-scaled private copy of a sound (S_StartSound)
void S_SoundListOut_f (void);	// "soundlistout" command: writes sound.log

// snd_music.c: CD tracks and level music as Ogg Vorbis / MP3 files
void		S_MusicInit (void);
qboolean	S_MusicPlay (int track, qboolean looping);	// CDAudio_Play's first step: true = a digital track plays, the CD stays silent
void		S_MusicPlayString (const char *spec, qboolean looping);	// CS_CDTRACK: numeric track or music/sound filename (.ogg/.mp3)
void		S_MusicStop (void);
void		S_MusicUpdate (void);
qboolean	S_MusicCommand (char *command, char *arg);	// the music part of the cd / ogg commands

// the sound code makes callbacks to the client for entitiy position
// information, so entities can be dynamically re-spatialized
void CL_GetEntitySoundOrigin (int ent, vec3_t org);
