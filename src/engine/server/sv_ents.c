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

#define KPLOG_AREA	LA_SERVER		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "server.h"

/*
=============================================================================

Encode a client frame onto the network channel

=============================================================================
*/

#if 0

// because there can be a lot of projectiles, there is a special
// network protocol for them
#define	MAX_PROJECTILES		64
edict_t	*projectiles[MAX_PROJECTILES];
int		numprojs;
cvar_t  *sv_projectiles;

qboolean SV_AddProjectileUpdate (edict_t *ent)
{
	if (!sv_projectiles)
		sv_projectiles = Cvar_Get("sv_projectiles", "1", 0);

	if (!sv_projectiles->value)
		return false;

	if (!(ent->svflags & SVF_PROJECTILE))
		return false;
	if (numprojs == MAX_PROJECTILES)
		return true;

	projectiles[numprojs++] = ent;
	return true;
}

void SV_EmitProjectileUpdate (sizebuf_t *msg)
{
	byte	bits[16];	// [modelindex] [48 bits] xyz p y 12 12 12 8 8 [entitynum] [e2]
	int		n, i;
	edict_t	*ent;
	int		x, y, z, p, yaw;
	int len;

	if (!numprojs)
		return;

	MSG_WriteByte (msg, numprojs);

	for (n=0 ; n<numprojs ; n++)
	{
		ent = projectiles[n];
		x = (int)(ent->s.origin[0]+4096)>>1;
		y = (int)(ent->s.origin[1]+4096)>>1;
		z = (int)(ent->s.origin[2]+4096)>>1;
		p = AngleToInt(256*ent->s.angles[0]/360)&255;
		yaw = AngleToInt(256*ent->s.angles[1]/360)&255;

		len = 0;
		bits[len++] = x;
		bits[len++] = (x>>8) | (y<<4);
		bits[len++] = (y>>4);
		bits[len++] = z;
		bits[len++] = (z>>8);
		if (ent->s.effects & EF_BLASTER)
			bits[len-1] |= 64;

		if (ent->s.old_origin[0] != ent->s.origin[0] ||
			ent->s.old_origin[1] != ent->s.origin[1] ||
			ent->s.old_origin[2] != ent->s.origin[2]) {
			bits[len-1] |= 128;
			x = (int)(ent->s.old_origin[0]+4096)>>1;
			y = (int)(ent->s.old_origin[1]+4096)>>1;
			z = (int)(ent->s.old_origin[2]+4096)>>1;
			bits[len++] = x;
			bits[len++] = (x>>8) | (y<<4);
			bits[len++] = (y>>4);
			bits[len++] = z;
			bits[len++] = (z>>8);
		}

		bits[len++] = p;
		bits[len++] = yaw;
		bits[len++] = ent->s.modelindex;

		bits[len++] = (ent->s.number & 0x7f);
		if (ent->s.number > 255) {
			bits[len-1] |= 128;
			bits[len++] = (ent->s.number >> 7);
		}

		for (i=0 ; i<len ; i++)
			MSG_WriteByte (msg, bits[i]);
	}
}
#endif

/*
=============
SV_EmitPacketEntities

Writes a delta update of an entity_state_t list to the message.
=============
*/
// Kingpin passes client->client_version as a 4th argument (the caller, SV_WriteFrameToClient, supplies it).
void SV_EmitPacketEntities (client_frame_t *from, client_frame_t *to, sizebuf_t *msg, int version)
{
	entity_state_t	*oldent = NULL;		// set whenever oldnum is not 9999
	int		from_num_entities;
	int		newindex;
	int		newnum;
	int		bits;
	entity_state_t	*newent = NULL;		// set whenever newnum is not 9999
	int		oldnum;
	int		oldindex;
	MSG_WriteByte (msg, svc_packetentities);

	if (!from)
		from_num_entities = 0;
	else
		from_num_entities = from->num_entities;

	newindex = 0;
	oldindex = 0;
	while (newindex < to->num_entities || oldindex < from_num_entities)
	{
		if (newindex >= to->num_entities)
			newnum = 0x7FFFFFFF;
		else
		{
			newent = &svs.client_entities[(to->first_entity+newindex)%svs.num_client_entities];
			newnum = newent->number;
		}

		if (oldindex >= from_num_entities)
			oldnum = 0x7FFFFFFF;
		else
		{
			oldent = &svs.client_entities[(from->first_entity+oldindex)%svs.num_client_entities];
			oldnum = oldent->number;
		}

		if (msg->maxsize - msg->cursize < 128)
			break;

		if (newnum == oldnum)
		{
			// Kingpin: closeorigin is set unless net_origin_offset is off or this is a periodic full update
			int		closeorigin;
			if (net_origin_offset->value != 0 && (sv.framenum + newnum) % 20 != 0)
				closeorigin = 1;
			else
				closeorigin = 0;	// delta update from old position
			// because the force parm is false, this will not result
			// in any bytes being emited if the entity has not changed at all
			// note that players are always 'newentities', this updates their oldorigin always
			// and prevents warping
			MSG_WriteDeltaEntity (oldent, newent, msg, false, false, closeorigin, version);
			oldindex++;
			newindex++;
			continue;
		}

		if (newnum < oldnum)
		{	// this is a new entity, send it from the baseline
			MSG_WriteDeltaEntity (&sv.baselines[newnum], newent, msg, true, true, 0, version);
			newindex++;
			continue;
		}

		if (newnum > oldnum)
		{	// the old entity isn't present in the new message
			bits = U_REMOVE;
			if (oldnum >= 256)
				bits |= U_NUMBER16 | U_MOREBITS1;

			MSG_WriteByte (msg,	bits&255 );
			if (bits & 0x0000ff00)
				MSG_WriteByte (msg,	(bits>>8)&255 );

			if (bits & U_NUMBER16)
				MSG_WriteShort (msg, oldnum);
			else
				MSG_WriteByte (msg, oldnum);

			oldindex++;
			continue;
		}
	}

	MSG_WriteShort (msg, 0);	// end of packetentities
}



/*
=============
SV_WritePlayerstateToClient

=============
*/
void SV_WritePlayerstateToClient (client_frame_t *from, client_frame_t *to, sizebuf_t *msg, int protocol)
{
	int				skinmask1;
	int				j;
	int				i;
	int				partmask;
	int				b;
	byte			partbits[MAX_MODEL_PARTS];
	player_state_t	*ops5;
	player_state_t	*ps7;
	int				k0;
	player_state_t	dummyn6;
	int				from_org32[3], from_vel32[3];
	int				pflags0;
	int				statbits;
	qboolean		kpx = (protocol == PROTOCOL_KPX) ? true : false;

	ps7 = &to->ps;
	if (!from)
	{
		memset (&dummyn6, 0, sizeof(dummyn6));
		ops5 = &dummyn6;
		from_org32[0] = from_org32[1] = from_org32[2] = 0;
		from_vel32[0] = from_vel32[1] = from_vel32[2] = 0;
	}
	else
	{
		ops5 = &from->ps;
		from_org32[0] = from->kpx_pm_origin[0];
		from_org32[1] = from->kpx_pm_origin[1];
		from_org32[2] = from->kpx_pm_origin[2];
		from_vel32[0] = from->kpx_pm_velocity[0];
		from_vel32[1] = from->kpx_pm_velocity[1];
		from_vel32[2] = from->kpx_pm_velocity[2];
	}

	//
	// determine what needs to be sent
	//
	pflags0 = 0;

	if (ps7->pmove.pm_type != ops5->pmove.pm_type)
		pflags0 |= PS_M_TYPE;

	if (kpx)
	{
		if (to->kpx_pm_origin[0] != from_org32[0]
			|| to->kpx_pm_origin[1] != from_org32[1]
			|| to->kpx_pm_origin[2] != from_org32[2])
			pflags0 |= PS_M_ORIGIN;
		if (to->kpx_pm_velocity[0] != from_vel32[0]
			|| to->kpx_pm_velocity[1] != from_vel32[1]
			|| to->kpx_pm_velocity[2] != from_vel32[2])
			pflags0 |= PS_M_VELOCITY;
	}
	else
	{
		if (ps7->pmove.origin[0] != ops5->pmove.origin[0]
			|| ps7->pmove.origin[1] != ops5->pmove.origin[1]
			|| ps7->pmove.origin[2] != ops5->pmove.origin[2] )
			pflags0 |= PS_M_ORIGIN;

		if (ps7->pmove.velocity[0] != ops5->pmove.velocity[0]
			|| ps7->pmove.velocity[1] != ops5->pmove.velocity[1]
			|| ps7->pmove.velocity[2] != ops5->pmove.velocity[2] )
			pflags0 |= PS_M_VELOCITY;
	}

	if (ps7->pmove.pm_time != ops5->pmove.pm_time)
		pflags0 |= PS_M_TIME;

	if (ps7->pmove.pm_flags != ops5->pmove.pm_flags)
		pflags0 |= PS_M_FLAGS;

	if (ps7->pmove.gravity != ops5->pmove.gravity)
		pflags0 |= PS_M_GRAVITY;

	if (ps7->pmove.delta_angles[0] != ops5->pmove.delta_angles[0]
		|| ps7->pmove.delta_angles[1] != ops5->pmove.delta_angles[1]
		|| ps7->pmove.delta_angles[2] != ops5->pmove.delta_angles[2] )
		pflags0 |= PS_M_DELTA_ANGLES;


	if (ps7->viewoffset[0] != ops5->viewoffset[0]
		|| ps7->viewoffset[1] != ops5->viewoffset[1]
		|| ps7->viewoffset[2] != ops5->viewoffset[2] )
		pflags0 |= PS_VIEWOFFSET;

	if (ps7->viewangles[0] != ops5->viewangles[0]
		|| ps7->viewangles[1] != ops5->viewangles[1]
		|| ps7->viewangles[2] != ops5->viewangles[2] )
		pflags0 |= PS_VIEWANGLES;

	if (ps7->kick_angles[0] != ops5->kick_angles[0]
		|| ps7->kick_angles[1] != ops5->kick_angles[1]
		|| ps7->kick_angles[2] != ops5->kick_angles[2] )
		pflags0 |= PS_KICKANGLES;

	if (ps7->blend[0] != ops5->blend[0]
		|| ps7->blend[1] != ops5->blend[1]
		|| ps7->blend[2] != ops5->blend[2]
		|| ps7->blend[3] != ops5->blend[3] )
		pflags0 |= PS_BLEND;

	if (ps7->fov != ops5->fov)
		pflags0 |= PS_FOV;

	if (ps7->rdflags != ops5->rdflags)
		pflags0 |= PS_RDFLAGS;

	if (ps7->gunframe != ops5->gunframe)
		pflags0 |= PS_WEAPONFRAME;

	// Kingpin: the gun index and the weapon model parts are sent with every player state
	pflags0 |= PS_WEAPONINDEX;

	//
	// write it
	//
	MSG_WriteByte (msg, svc_playerinfo);
	MSG_WriteShort (msg, pflags0);

	//
	// write the pmove_state_t
	//
	if (pflags0 & PS_M_TYPE)
		MSG_WriteByte (msg, ps7->pmove.pm_type);

	if (pflags0 & PS_M_ORIGIN)
	{
		if (kpx)
		{
			MSG_WriteLong (msg, to->kpx_pm_origin[0]);
			MSG_WriteLong (msg, to->kpx_pm_origin[1]);
			MSG_WriteLong (msg, to->kpx_pm_origin[2]);
		}
		else
		{
			MSG_WriteShort (msg, ps7->pmove.origin[0]);
			MSG_WriteShort (msg, ps7->pmove.origin[1]);
			MSG_WriteShort (msg, ps7->pmove.origin[2]);
		}
	}

	if (pflags0 & PS_M_VELOCITY)
	{
		if (kpx)
		{
			MSG_WriteLong (msg, to->kpx_pm_velocity[0]);
			MSG_WriteLong (msg, to->kpx_pm_velocity[1]);
			MSG_WriteLong (msg, to->kpx_pm_velocity[2]);
		}
		else
		{
			MSG_WriteShort (msg, ps7->pmove.velocity[0]);
			MSG_WriteShort (msg, ps7->pmove.velocity[1]);
			MSG_WriteShort (msg, ps7->pmove.velocity[2]);
		}
	}

	if (pflags0 & PS_M_TIME)
		MSG_WriteByte (msg, ps7->pmove.pm_time);

	if (pflags0 & PS_M_FLAGS)
		MSG_WriteByte (msg, ps7->pmove.pm_flags);

	if (pflags0 & PS_M_GRAVITY)
		MSG_WriteShort (msg, ps7->pmove.gravity);

	if (pflags0 & PS_M_DELTA_ANGLES)
	{
		MSG_WriteShort (msg, ps7->pmove.delta_angles[0]);
		MSG_WriteShort (msg, ps7->pmove.delta_angles[1]);
		MSG_WriteShort (msg, ps7->pmove.delta_angles[2]);
	}

	//
	// write the rest of the player_state_t
	//
	if (pflags0 & PS_VIEWOFFSET)
	{
		MSG_WriteChar (msg, ps7->viewoffset[0]*4);
		MSG_WriteChar (msg, ps7->viewoffset[1]*4);
		MSG_WriteAngle16 (msg, ps7->viewoffset[2]);	// Kingpin: the third component is a 16 bit angle
	}

	if (pflags0 & PS_VIEWANGLES)
	{
		MSG_WriteAngle16 (msg, ps7->viewangles[0]);
		MSG_WriteAngle16 (msg, ps7->viewangles[1]);
		MSG_WriteAngle16 (msg, ps7->viewangles[2]);
	}

	if (pflags0 & PS_KICKANGLES)
	{
		MSG_WriteChar (msg, ps7->kick_angles[0]*4);
		MSG_WriteChar (msg, ps7->kick_angles[1]*4);
		MSG_WriteChar (msg, ps7->kick_angles[2]*4);
	}

	if (pflags0 & PS_WEAPONINDEX)
	{
		if (kpx)
			MSG_WriteShort (msg, ps7->gunindex);
		else
			MSG_WriteByte (msg, ps7->gunindex);

		// the weapon model parts: a mask of the parts with something to send, then per part what changed
		partmask = 0;
		for (i=0 ; i<MAX_MODEL_PARTS ; i++)
		{
			b = MSG_ModelPartChanges (&ops5->model_parts[i], &ps7->model_parts[i]);
			partbits[i] = b;
			if (b)
				partmask |= 1<<i;
		}
		MSG_WriteByte (msg, partmask);

		for (i=0 ; i<MAX_MODEL_PARTS ; i++)
		{
			if (!(partmask & (1<<i))) continue;
			b = partbits[i];
			MSG_WriteByte (msg, b);

			if (b & 1)
			{
				if (kpx)
					MSG_WriteShort (msg, ps7->model_parts[i].modelindex);
				else
					MSG_WriteByte (msg, ps7->model_parts[i].modelindex);
			}
			if (b & 2)
				MSG_WriteByte (msg, ps7->model_parts[i].invisible_objects);
			if (b & 4)
			{
				skinmask1 = 0;
				for (j=0 ; j<MAX_MODELPART_OBJECTS ; j++)
				{
					if (ps7->model_parts[i].skinnum[j] != ops5->model_parts[i].skinnum[j])
						skinmask1 |= 1<<j;
				}
				MSG_WriteByte (msg, skinmask1);
				for (j=0 ; j<MAX_MODELPART_OBJECTS ; j++)
				{
					if (skinmask1 & (1<<j))
						MSG_WriteByte (msg, ps7->model_parts[i].skinnum[j]);
				}
			}
		}
	}

	if (pflags0 & PS_WEAPONFRAME)
	{
		if (kpx)
			MSG_WriteShort (msg, ps7->gunframe);
		else
			MSG_WriteByte (msg, ps7->gunframe);
		MSG_WriteChar (msg, ps7->gunoffset[0]*4);
		MSG_WriteChar (msg, ps7->gunoffset[1]*4);
		MSG_WriteChar (msg, ps7->gunoffset[2]*4);
		MSG_WriteChar (msg, ps7->gunangles[0]*4);
		MSG_WriteChar (msg, ps7->gunangles[1]*4);
		MSG_WriteChar (msg, ps7->gunangles[2]*4);
	}

	if (pflags0 & PS_BLEND)
	{
		MSG_WriteByte (msg, ps7->blend[0]*255);
		MSG_WriteByte (msg, ps7->blend[1]*255);
		MSG_WriteByte (msg, ps7->blend[2]*255);
		MSG_WriteByte (msg, ps7->blend[3]*255);
	}
	if (pflags0 & PS_FOV)
		MSG_WriteByte (msg, ps7->fov);
	if (pflags0 & PS_RDFLAGS)
		MSG_WriteByte (msg, ps7->rdflags);

	// send stats
	statbits = 0;
	for (k0=0 ; k0<MAX_STATS ; k0++)
		if (ps7->stats[k0] != ops5->stats[k0])
			statbits |= 1u<<k0;
	MSG_WriteLong (msg, statbits);
	for (k0=0 ; k0<MAX_STATS ; k0++)
		if (statbits & (1u<<k0) )
			MSG_WriteShort (msg, ps7->stats[k0]);
}


/*
=============================================================================

Build a client frame structure

=============================================================================
*/

static byte	*fatpvs;
static int	fatpvs_cap;

#define	SV_MAX_FRAMELEN			(MAX_MSGLEN - 8)	// a server packet's header is two sequence numbers
#define	SV_MIN_FRAME_ENTITIES	64					// an overflowing frame is trimmed down to this many entities

/*
==================
SV_WriteFrameToClient
==================
*/
void SV_WriteFrameToClient (client_t *client, sizebuf_t *msg)
{
	client_frame_t		*frame, *oldframe;
	int					lastframe;
	byte				head[MAX_MSGLEN];
	int					headsize;

//Com_Printf ("%i -> %i\n", client->lastframe, sv.framenum);
	// this is the frame we are creating
	frame = &client->frames[sv.framenum & UPDATE_MASK];

	if (client->lastframe <= 0)
	{	// client is asking for a retransmit
		oldframe = NULL;
		lastframe = -1;
	}
	else if (sv.framenum - client->lastframe >= (UPDATE_BACKUP - 3) )
	{	// client hasn't gotten a good message through in a long time
//		Com_Printf ("%s: Delta request from out-of-date packet.\n", client->name);
		oldframe = NULL;
		lastframe = -1;
	}
	else
	{	// we have a valid message to delta from
		oldframe = &client->frames[client->lastframe & UPDATE_MASK];
		lastframe = client->lastframe;
	}

	MSG_WriteByte (msg, svc_frame);
	MSG_WriteLong (msg, sv.framenum);
	MSG_WriteLong (msg, lastframe);	// what we are delta'ing from
	MSG_WriteByte (msg, client->surpressCount);	// rate dropped packets
	client->surpressCount = 0;

	// send over the areabits (clamp to 32 bytes for Protocol 32, up to sizeof(areabits)=64 for Protocol 33)
	{
		int max_ab = (client->protocol == PROTOCOL_KPX) ? (int)sizeof(frame->areabits) : (MAX_MAP_AREAS / 8);
		int send_ab = frame->areabytes;
		if (send_ab < 0)
			send_ab = 0;
		if (send_ab > max_ab)
			send_ab = max_ab;
		MSG_WriteByte (msg, send_ab);
		SZ_Write (msg, frame->areabits, send_ab);
	}

	// delta encode the playerstate
	{
		int proto = (client->protocol == PROTOCOL_KPX) ? PROTOCOL_KPX : PROTOCOL_VERSION;
		int prev_proto = MSG_GetWriteProtocol ();
		MSG_SetWriteProtocol (proto);
		SV_WritePlayerstateToClient (oldframe, frame, msg, proto);

		if (proto == PROTOCOL_KPX)
		{
			// KPX Protocol 33 supports 64 KB fragmented packets; write full entity list
			SV_EmitPacketEntities (oldframe, frame, msg, client->client_version);
		}
		else
		{
			headsize = msg->cursize;
			memcpy (head, msg->data, headsize);
			msg->maxsize = SV_MAX_FRAMELEN;

			// delta encode the entities, leaving out the last ones until they fit
			for (;;)
			{
				SV_EmitPacketEntities (oldframe, frame, msg, client->client_version);
				if (!msg->overflowed || frame->num_entities <= SV_MIN_FRAME_ENTITIES)
					break;

				// the message holds what was written past its end, about 12 bytes an entity
				frame->num_entities -= msg->cursize / 12 + 1;
				if (frame->num_entities < SV_MIN_FRAME_ENTITIES)
					frame->num_entities = SV_MIN_FRAME_ENTITIES;

				SZ_Clear (msg);
				SZ_Write (msg, head, headsize);
			}
		}

		// the datagram is dropped, not the frame
		if (msg->cursize + client->datagram.cursize > msg->maxsize)
			client->datagram.overflowed = true;

		MSG_SetWriteProtocol (prev_proto);
	}
}	// 32767 is MAX_MAP_LEAFS

/*
============
SV_FatPVS

The client will interpolate the view position,
so we can't use a single PVS point
===========
*/
void SV_FatPVS (vec3_t org)
{
	int		leafs[64];
	int		i, j, count;
	int		longs;
	byte	*src;
	vec3_t	mins, maxs;

	for (i=0 ; i<3 ; i++)
	{
		mins[i] = org[i] - 8;
		maxs[i] = org[i] + 8;
	}

	count = CM_BoxLeafnums (mins, maxs, leafs, 64, NULL);
	if (count < 1)
		Com_Error (ERR_FATAL, "SV_FatPVS: count < 1");
	longs = (CM_NumClusters()+31)>>5;
	if (longs < 1)
		longs = 1;
	if ((longs << 2) > fatpvs_cap)
	{
		int		newcap = (longs << 2);
		byte	*p = (byte *)realloc (fatpvs, newcap);
		if (!p)
			Com_Error (ERR_FATAL, "SV_FatPVS: out of memory");
		fatpvs = p;
		fatpvs_cap = newcap;
	}

	// convert leafs to clusters
	for (i=0 ; i<count ; i++)
		leafs[i] = CM_LeafCluster(leafs[i]);

	memcpy (fatpvs, CM_ClusterPVS(leafs[0]), longs<<2);
	// or in all the other leaf bits
	for (i=1 ; i<count ; i++)
	{
		for (j=0 ; j<i ; j++)
			if (leafs[i] == leafs[j])
				break;
		if (j != i)
			continue;		// already have the cluster we want
		src = CM_ClusterPVS(leafs[i]);
		for (j=0 ; j<longs ; j++)		// longs counts 32-bit words
			((uint32_t *)fatpvs)[j] |= ((uint32_t *)src)[j];
	}
}


#ifdef KPX_ENABLE_VISUAL_ARMOR
static unsigned int SV_ArmorWearCodeFromStat (int raw)
{
	int	v, base;

	if (raw > 0 && raw < 1024)
	{
		v = raw;
		base = 1;
	}
	else if (raw > 1024 && raw < 2000)
	{
		/* Ignore >= 2000 (e.g. MonkeyMod/Joybots 2023 spawn-invincibility HUD flash) */
		v = raw - 1024;
		base = 4;
	}
	else
		return 0;

	if (v >= 67)
		return (unsigned int)base;
	if (v >= 34)
		return (unsigned int)(base + 1);
	return (unsigned int)(base + 2);
}
#endif

static int SV_TeamFromSkinString (const char *skin_cs)
{
	const char	*p, *slash;
	const char	*body, *legs;

	if (!skin_cs || !skin_cs[0])
		return 0;
	p = strchr (skin_cs, '\\');
	if (!p)
		return 0;
	slash = strchr (p + 1, '/');
	if (!slash || strlen (slash) < 12)
		return 0;

	body = slash + 5;
	legs = slash + 9;

	if (legs[0] == '0' && legs[1] == '5' && legs[2] >= '6' && legs[2] <= '8')
		return 1;
	if (legs[0] == '0' && legs[1] == '3' && legs[2] >= '0' && legs[2] <= '3')
		return 2;
	if (body[0] == '0' && body[1] == '5' && body[2] >= '6' && body[2] <= '8')
		return 1;
	if (body[0] == '0' && body[1] == '9' && body[2] == '1')
		return 1;
	if (body[0] == '0' && body[1] == '3' && (body[2] == '0' || body[2] == '1' || body[2] == '2' || body[2] == '5'))
		return 2;
	return 0;
}

/*
=============
SV_BuildClientFrame

Decides which entities are going to be visible to the client, and
copies off the playerstat and areabits.
=============
*/
void SV_BuildClientFrame (client_t *client)
{
	int		e, i;
	vec3_t	org;
	edict_t	*ent;
	edict_t	*clent;
	client_frame_t	*frame;
	entity_state_t	*state;
	int		l;
	int		clientarea, clientcluster;
	int		leafnum;
	byte	*clientphs;
	byte	*bitvector;

	clent = client->edict;
	if (!clent->client)
		return;		// not in game yet

#if 0
	numprojs = 0; // no projectiles yet
#endif

	// this is the frame we are creating
	frame = &client->frames[sv.framenum & UPDATE_MASK];

	frame->senttime = svs.realtime; // save it for ping calc later

	// find the client's PVS
	SV_GetClientPmoveEx (clent, frame->kpx_pm_origin, frame->kpx_pm_velocity);
	for (i=0 ; i<3 ; i++)
		org[i] = frame->kpx_pm_origin[i]*0.125f + clent->client->ps.viewoffset[i];

	leafnum = CM_PointLeafnum (org);
	clientarea = CM_LeafArea (leafnum);
	clientcluster = CM_LeafCluster (leafnum);

	// calculate the visible areas
	frame->areabytes = CM_WriteAreaBits (frame->areabits, clientarea);

	// grab the current player_state_t
	frame->ps = clent->client->ps;


	SV_FatPVS (org);
	clientphs = CM_ClusterPHS (clientcluster);

	// build up the list of visible entities
	frame->num_entities = 0;
	frame->first_entity = svs.next_client_entities;

	// kpded2's GMF_CLIENTNOENTS: the game asked for no entities for this client (a spectator not allowed to watch)
	if ((svs.game_features & GMF_CLIENTNOENTS) && SV_GCLIENT_EXT (clent)->noents)
		return;

	{
		qboolean is_crash_srv = (Q_strncasecmp (Cvar_VariableString ("game"), "crash", 5) == 0) ? true : false;
		qboolean team_outline_pvs = is_crash_srv
			? (Cvar_VariableValue ("crash_team_outline") != 0.0f)
			: (Cvar_VariableValue ("sv_team_outline") != 0.0f);
#ifdef KPX_ENABLE_VISUAL_ARMOR
		qboolean visual_armor_on = (Cvar_VariableValue ("sv_visual_armor") != 0.0f) ? true : false;
#endif
		qboolean teamplay_on = (!is_crash_srv && Cvar_VariableValue ("teamplay") != 0.0f) ? true : false;
		int max_cl = (int)maxclients->value;
		int cs_ps = sv.kpx_active ? (int)sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;
		int cl_team_bit = clent->s.renderfx2 & (RF2_TEAM1 | RF2_TEAM2);

	for (e=1 ; e<ge->num_edicts ; e++)
	{
		qboolean keep_team_outline = false;
		ent = EDICT_NUM(e);

		// ignore ents without visible models
		if (ent->svflags & SVF_NOCLIENT)
			continue;

		// ignore ents without visible models unless they have an effect
		if (!ent->s.num_parts && !ent->s.modelindex && !ent->s.effects && !ent->s.sound
			&& !ent->s.event)
			continue;

		// KPX: replicate alive same-team teammates across PVS walls when team wall-outline is active
		if (team_outline_pvs && cl_team_bit && ent != clent && e >= 1 && e <= (int)maxclients->value
			&& ent->solid == SOLID_BBOX && (ent->s.renderfx2 & (RF2_TEAM1 | RF2_TEAM2)) == cl_team_bit)
		{
			keep_team_outline = true;
		}

		// ignore if not touching a PV leaf
		if (ent != clent && !keep_team_outline)
		{
			// check area
			if (!CM_AreasConnected (clientarea, ent->areanum))
			{	// doors can legally straddle two areas, so
				// we may need to check another one
				if (!ent->areanum2
					|| !CM_AreasConnected (clientarea, ent->areanum2))
					continue;		// blocked by a door
			}

			// beams check the PHS, everything else the PVS
			// FIXME: if an ent has a model and a sound, but isn't
			// in the PVS, only the PHS, clear the model
			if (ent->s.renderfx & RF_BEAM)
				bitvector = clientphs;
			else
				bitvector = fatpvs;

			if (ent->num_clusters == -1)
			{	// too many leafs for individual check, go by headnode
				if (!CM_HeadnodeVisible (ent->headnode, bitvector))
					continue;
			}
			else
			{	// check individual leafs
				for (i=0 ; i < ent->num_clusters ; i++)
				{
					l = ent->clusternums[i];
					if (bitvector[l >> 3] & (1 << (l&7) ))
						break;
				}
				if (i == ent->num_clusters)
					continue;		// not visible
			}

			if (!(ent->s.renderfx & RF_BEAM) && !ent->s.modelindex && !ent->s.num_parts)
			{	// don't send sounds if they will be attenuated away
				vec3_t	delta;
				float	len;

				VectorSubtract (org, ent->s.origin, delta);
				len = VectorLength (delta);
				if (len > 400)
					continue;
			}
		}

#if 0
		if (SV_AddProjectileUpdate(ent))
			continue; // added as a special projectile
#endif

		// add it to the circular client_entities array
		state = &svs.client_entities[svs.next_client_entities%svs.num_client_entities];
		if (ent->s.number != e)
		{
			Com_DPrintf ("FIXING ENT->S.NUMBER!!!\n");
			ent->s.number = e;
		}
		*state = ent->s;

		/* KPX: automatic server-side team-bit (and optional visual armor) fallback for 3rd-party / Joybots game DLLs
		 * that do not write RF2_TEAM* (or RF2_ARMOR_*) bits. */
		if (e >= 1 && e <= max_cl && ent->inuse && ent->client
			&& ent->client->ps.stats[STAT_HEALTH] > 0
			&& (state->modelindex == 255 || state->num_parts > 0))
		{
#ifdef KPX_ENABLE_VISUAL_ARMOR
			if (visual_armor_on
				&& (state->renderfx2 & (RF2_ARMOR_HEAD_MASK | RF2_ARMOR_BODY_MASK | RF2_ARMOR_LEGS_MASK)) == 0)
			{
				unsigned int ah = SV_ArmorWearCodeFromStat (ent->client->ps.stats[STAT_ARMOR1]);
				unsigned int ab = SV_ArmorWearCodeFromStat (ent->client->ps.stats[STAT_ARMOR2]);
				unsigned int al = SV_ArmorWearCodeFromStat (ent->client->ps.stats[STAT_ARMOR3]);

				if (ah || ab || al)
				{
					state->renderfx2 |= (ah << RF2_ARMOR_HEAD_SHIFT)
						| (ab << RF2_ARMOR_BODY_SHIFT)
						| (al << RF2_ARMOR_LEGS_SHIFT);
				}
			}
#endif
			if (teamplay_on && (state->renderfx2 & (RF2_TEAM1 | RF2_TEAM2)) == 0)
			{
				int t = 0;
				if (svs.game_features & GMF_CLIENTTEAM)
					t = SV_GCLIENT_EXT (ent)->team;
				if (t != 1 && t != 2 && sv.configstrings)
					t = SV_TeamFromSkinString (sv.configstrings[cs_ps + (e - 1)]);
				if (t == 1)
					state->renderfx2 |= RF2_TEAM1;
				else if (t == 2)
					state->renderfx2 |= RF2_TEAM2;
			}
		}

		// don't mark players missiles as solid
		if (ent->owner == client->edict)
			state->solid = 0;

		// kpded2's GMF_CLIENTPOV: the player this client looks through (eyecam chase) is sent without a model, so it is not in the
		// way of the view; its sounds, effects and events stay. Not solid, so its name is not shown under the crosshair
		if ((svs.game_features & GMF_CLIENTPOV) && e == SV_GCLIENT_EXT (clent)->pov + 1 && ent != clent)
		{
			state->modelindex = 0;
			state->num_parts = 0;
			state->solid = 0;
		}

		svs.next_client_entities++;
		frame->num_entities++;
	}
	}
}


/*
==================
SV_RecordDemoMessage

Save everything in the world out without deltas.
Used for recording footage for merged or assembled demos
==================
*/
void SV_RecordDemoMessage (void)
{
	int			e;
	edict_t		*ent;
	entity_state_t	nostate;
	sizebuf_t	buf;
	static byte	buf_data[KPX_MAX_MSGLEN];
	int			len;
	int			prev_proto;
	int			proto;
	qboolean	truncated = false;
	static int	last_warn_frame = -1000;

	if (!svs.demofile)
		return;

	memset (&nostate, 0, sizeof(nostate));
	SZ_Init (&buf, buf_data, sizeof(buf_data));
	buf.allowoverflow = true;

	proto = sv.kpx_active ? PROTOCOL_KPX : PROTOCOL_VERSION;
	prev_proto = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (proto);

	// write a frame message that doesn't contain a player_state_t
	MSG_WriteByte (&buf, svc_frame);
	MSG_WriteLong (&buf, sv.framenum);

	MSG_WriteByte (&buf, svc_packetentities);

	e = 1;
	ent = EDICT_NUM(e);
	while (e < ge->num_edicts)
	{
		// ignore ents without visible models unless they have an effect
		if (ent->inuse &&
			ent->s.number &&
			(ent->client || ent->s.num_parts || ent->s.modelindex || ent->s.effects || ent->s.sound || ent->s.event) &&
			!(ent->svflags & SVF_NOCLIENT))
		{
			int saved_cur = buf.cursize;
			MSG_WriteDeltaEntity (&nostate, &ent->s, &buf, false, true, 0, 121);
			/* Reserve at least 2 bytes for the end-of-packetentities short 0 */
			if (buf.overflowed || buf.cursize + 2 > buf.maxsize)
			{
				buf.cursize = saved_cur;
				buf.overflowed = false;
				truncated = true;
				break;
			}
		}

		e++;
		ent = EDICT_NUM(e);
	}

	MSG_WriteShort (&buf, 0);		// end of packetentities

	// now add the accumulated multicast information if it fits cleanly
	if (!svs.demo_multicast.overflowed && svs.demo_multicast.cursize > 0)
	{
		if (buf.cursize + svs.demo_multicast.cursize <= buf.maxsize)
			SZ_Write (&buf, svs.demo_multicast.data, svs.demo_multicast.cursize);
		else
			truncated = true;
	}
	SZ_Clear (&svs.demo_multicast);
	MSG_SetWriteProtocol (prev_proto);

	if (truncated && (sv.framenum - last_warn_frame >= 100 || sv.framenum < last_warn_frame))
	{
		last_warn_frame = sv.framenum;
		Com_Printf ("SV_RecordDemoMessage: frame %i exceeded %i bytes; trailing entities/multicast trimmed.\n",
			sv.framenum, (int)sizeof(buf_data));
	}

	if (buf.overflowed || buf.cursize <= 0 || buf.cursize > (int)sizeof(buf_data))
		return;

	// now write the entire message to the file, prefixed by the length
	len = LittleLong (buf.cursize);
	fwrite (&len, 4, 1, svs.demofile);
	fwrite (buf.data, buf.cursize, 1, svs.demofile);
}

