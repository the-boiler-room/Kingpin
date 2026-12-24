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

#define KPLOG_AREA	LA_NET		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "qcommon.h"

/*

packet header
-------------
31	sequence
1	does this message contain a reliable payload
31	acknowledge sequence
1	acknowledge receipt of even/odd message
16	qport

The remote connection never knows if it missed a reliable message, the
local side detects that it has been dropped by seeing a sequence acknowledge
higher thatn the last reliable sequence, but without the correct evon/odd
bit for the reliable set.

If the sender notices that a reliable message has been dropped, it will be
retransmitted.  It will not be retransmitted again until a message after
the retransmit has been acknowledged and the reliable still failed to get there.

if the sequence number is -1, the packet should be handled without a netcon

The reliable message can be added to at any time by doing
MSG_Write* (&netchan->message, <data>).

If the message buffer is overflowed, either by a single message, or by
multiple frames worth piling up while the last reliable transmit goes
unacknowledged, the netchan signals a fatal error.

Reliable messages are always placed first in a packet, then the unreliable
message is included if there is sufficient room.

To the receiver, there is no distinction between the reliable and unreliable
parts of the message, they are just processed out as a single larger message.

Illogical packet sequence numbers cause the packet to be dropped, but do
not kill the connection.  This, combined with the tight window of valid
reliable acknowledgement numbers provides protection against malicious
address spoofing.


The qport field is a workaround for bad address translating routers that
sometimes remap the client's source port on a packet during gameplay.

If the base part of the net address matches and the qport matches, then the
channel matches even if the IP port differs.  The IP port should be updated
to the new value before sending out any replies.


If there is no information that needs to be transfered on a given frame,
such as during the connection stage while waiting for the client to load,
then a packet only needs to be delivered if there is something in the
unacknowledged reliable
*/

cvar_t		*showpackets;
cvar_t		*showdrop;
cvar_t		*qport;

netadr_t	net_from;
sizebuf_t	net_message;
byte		net_message_buffer[MAX_MSGLEN];

/*
===============
Netchan_Init

===============
*/
void Netchan_Init (void)
{
	int		port;

	// pick a port value that should be nice and random
	port = Sys_Milliseconds() & 0xffff;

	showpackets = Cvar_Get ("showpackets", "0", 0);
	showdrop = Cvar_Get ("showdrop", "0", 0);
	qport = Cvar_Get ("qport", va("%i", port), CVAR_NOSET);
}

/*
===============
Netchan_OutOfBand

Sends an out-of-band datagram
================
*/
void Netchan_OutOfBand (int net_socket, netadr_t adr, int length, byte *data)
{
	sizebuf_t	send;
	byte		send_buf[MAX_MSGLEN];

// write the packet header
	SZ_Init (&send, send_buf, sizeof(send_buf));
	
	MSG_WriteLong (&send, -1);	// -1 sequence means out of band
	SZ_Write (&send, data, length);

// send the datagram
	NET_SendPacket (net_socket, send.cursize, send.data, adr);
}

/*
===============
Netchan_OutOfBandPrint

Sends a text message in an out-of-band datagram
================
*/
void Netchan_OutOfBandPrint (int net_socket, netadr_t adr, char *format, ...)
{
	va_list		argptr;
	static char		string[MAX_MSGLEN - 4];
	
	va_start (argptr, format);
	vsnprintf (string, sizeof(string), format, argptr);
	va_end (argptr);

	Netchan_OutOfBand (net_socket, adr, strlen(string), (byte *)string);
}


/*
==============
Netchan_Setup

called to open a channel to a remote system
==============
*/
void Netchan_Setup (netsrc_t sock, netchan_t *chan, netadr_t adr, int qport)
{
	memset (chan, 0, sizeof(*chan));
	
	chan->sock = sock;
	chan->remote_address = adr;
	chan->qport = qport;
	chan->last_received = curtime;
	chan->incoming_sequence = 0;
	chan->outgoing_sequence = 1;
	chan->incoming_reliable_sent = -1;

	SZ_Init (&chan->message, chan->message_buf, sizeof(chan->message_buf));
	SZ_Init (&chan->message2, chan->message2_buf, sizeof(chan->message2_buf));
	chan->message2.allowoverflow = true;
	chan->message.allowoverflow = true;
}

void Netchan_FreeKPX (netchan_t *chan)
{
	if (!chan)
		return;
	if (chan->kpx_message_buf && chan->message.data == chan->kpx_message_buf && chan->message.cursize > 0)
	{
		if (chan->message.cursize <= (int)sizeof(chan->message_buf))
			memcpy (chan->message_buf, chan->kpx_message_buf, (size_t)chan->message.cursize);
		else
			chan->message.cursize = 0;
	}
	if (chan->kpx_reliable_buf && chan->reliable_length > 0)
	{
		if (chan->reliable_length <= (int)sizeof(chan->reliable_buf))
			memcpy (chan->reliable_buf, chan->kpx_reliable_buf, (size_t)chan->reliable_length);
		else
			chan->reliable_length = 0;
	}
	if (chan->kpx_frag_recv_buf && net_message.data == chan->kpx_frag_recv_buf)
	{
		int copy_len = net_message.cursize;
		if (copy_len < 0)
			copy_len = 0;
		if (copy_len > (int)sizeof(net_message_buffer))
			copy_len = (int)sizeof(net_message_buffer);
		if (copy_len > 0)
			memcpy (net_message_buffer, chan->kpx_frag_recv_buf, (size_t)copy_len);
		net_message.data = net_message_buffer;
		net_message.maxsize = sizeof(net_message_buffer);
		net_message.cursize = copy_len;
		if (net_message.readcount > copy_len)
			net_message.readcount = copy_len;
	}
	free (chan->kpx_message_buf);
	free (chan->kpx_reliable_buf);
	free (chan->kpx_frag_send_buf);
	free (chan->kpx_frag_recv_buf);
	chan->kpx_message_buf = NULL;
	chan->kpx_reliable_buf = NULL;
	chan->kpx_frag_send_buf = NULL;
	chan->kpx_frag_recv_buf = NULL;
	chan->kpx_frag_enabled = false;
	chan->kpx_max_msglen = 0;
	chan->kpx_frag_recv_seq = 0;
	chan->kpx_frag_recv_len = 0;
	chan->kpx_frag_recv_count = 0;
	chan->kpx_frag_start_ms = 0;
	chan->kpx_frag_recv_reliable = false;
	chan->message.data = chan->message_buf;
	chan->message.maxsize = sizeof(chan->message_buf);
	if (chan->message.cursize > chan->message.maxsize)
		chan->message.cursize = chan->message.maxsize;
}

void Netchan_EnableKPX (netchan_t *chan, int max_msglen)
{
	int usable;
	byte *old_msg_data;
	int old_msg_cur;
	qboolean recv_active;
	int preserve_rcv = 0;

	if (!chan)
		return;
	if (max_msglen < MAX_MSGLEN)
		max_msglen = MAX_MSGLEN;

	recv_active = (chan->kpx_frag_recv_buf && net_message.data == chan->kpx_frag_recv_buf) ? true : false;
	if (chan->kpx_frag_recv_buf && chan->kpx_frag_recv_seq == 0 && chan->kpx_frag_recv_len > 0)
		preserve_rcv = chan->kpx_frag_recv_len;
	if (recv_active && net_message.cursize > preserve_rcv)
		preserve_rcv = net_message.cursize;
	if (preserve_rcv > 0 && max_msglen < preserve_rcv)
		max_msglen = preserve_rcv;

	if (chan->kpx_frag_enabled && chan->kpx_max_msglen == max_msglen)
		return;

	old_msg_data = chan->message.data;
	old_msg_cur = chan->message.cursize;
	usable = max_msglen - 16;

	{
		byte *new_msg = (byte *)calloc (1, (size_t)max_msglen);
		byte *new_rel = (byte *)calloc (1, (size_t)max_msglen);
		byte *new_snd = (byte *)calloc (1, (size_t)max_msglen);
		byte *new_rcv = (byte *)calloc (1, (size_t)max_msglen);

		if (!new_msg || !new_rel || !new_snd || !new_rcv)
		{
			free (new_msg);
			free (new_rel);
			free (new_snd);
			free (new_rcv);
			Com_Error (ERR_FATAL, "Netchan_EnableKPX: out of memory (%i)", max_msglen);
		}
		if (old_msg_data && old_msg_cur > 0 && old_msg_cur <= usable)
			memcpy (new_msg, old_msg_data, (size_t)old_msg_cur);
		if (chan->reliable_length > 0 && chan->reliable_length <= usable)
		{
			byte *src_rel = chan->kpx_reliable_buf ? chan->kpx_reliable_buf : chan->reliable_buf;
			memcpy (new_rel, src_rel, (size_t)chan->reliable_length);
		}
		if (chan->kpx_frag_recv_buf && preserve_rcv > 0 && preserve_rcv <= max_msglen)
			memcpy (new_rcv, chan->kpx_frag_recv_buf, (size_t)preserve_rcv);
		free (chan->kpx_message_buf);
		free (chan->kpx_reliable_buf);
		free (chan->kpx_frag_send_buf);
		free (chan->kpx_frag_recv_buf);

		chan->kpx_message_buf = new_msg;
		chan->kpx_reliable_buf = new_rel;
		chan->kpx_frag_send_buf = new_snd;
		chan->kpx_frag_recv_buf = new_rcv;
		if (recv_active)
		{
			net_message.data = new_rcv;
			net_message.maxsize = max_msglen;
		}
	}

	chan->kpx_frag_enabled = true;
	chan->kpx_max_msglen = max_msglen;
	chan->kpx_frag_recv_seq = 0;
	chan->kpx_frag_recv_len = (preserve_rcv > 0) ? preserve_rcv : 0;
	chan->kpx_frag_recv_count = 0;
	chan->kpx_frag_start_ms = 0;
	chan->kpx_frag_recv_reliable = false;

	chan->message.data = chan->kpx_message_buf;
	chan->message.maxsize = usable;
	chan->message.cursize = (old_msg_cur <= usable) ? old_msg_cur : 0;
}


/*
===============
Netchan_CanReliable

Returns true if the last reliable message has acked
================
*/
qboolean Netchan_CanReliable (netchan_t *chan)
{
	if (chan->reliable_length)
		return false;			// waiting for ack
	return true;
}


qboolean Netchan_NeedReliable (netchan_t *chan)
{
	qboolean	send_reliable;

// if the remote side dropped the last reliable message, resend it
	send_reliable = false;

	if (chan->incoming_acknowledged > chan->last_reliable_sequence
	&& chan->incoming_reliable_acknowledged != chan->reliable_sequence)
		send_reliable = true;

// if the reliable transmit buffer is empty, copy the current message out
	if (!chan->reliable_length && chan->message.cursize)
	{
		send_reliable = true;
	}

	return send_reliable;
}

/*
===============
Netchan_Transmit

tries to send an unreliable message to a connection, and handles the
transmition / retransmition of the reliable messages.

A 0 length will still generate a packet and deal with the reliable messages.
================
*/
void Netchan_Transmit (netchan_t *chan, int length, byte *data)
{
	sizebuf_t	send;
	byte		send_buf[MAX_MSGLEN];
	qboolean	send_reliable;
	unsigned	w1, w2;
	byte		*rel_buf;

// check for message overflow
	if (chan->message.overflowed)
	{
		chan->fatal_error = true;
		Com_Printf ("%s:Outgoing message overflow\n"
			, NET_AdrToString (chan->remote_address));
		return;
	}

	rel_buf = chan->kpx_frag_enabled ? chan->kpx_reliable_buf : chan->reliable_buf;
	send_reliable = Netchan_NeedReliable (chan);

	if (!chan->reliable_length && chan->message.cursize)
	{
		byte *msg_src = chan->kpx_frag_enabled ? chan->kpx_message_buf : chan->message_buf;
		memcpy (rel_buf, msg_src, chan->message.cursize);
		chan->reliable_length = chan->message.cursize;
		chan->message.cursize = 0;
		chan->reliable_sequence ^= 1;
	}

	{
		int rel_len = send_reliable ? chan->reliable_length : 0;
		int total_len = rel_len + length;

		if (chan->kpx_frag_enabled && total_len > KPX_FRAG_MTU)
		{
			unsigned	seq = chan->outgoing_sequence;
			int			offset = 0;

			if (total_len > chan->kpx_max_msglen)
			{
				length = chan->kpx_max_msglen - rel_len;
				if (length < 0)
					length = 0;
				total_len = rel_len + length;
			}
			if (rel_len > 0)
			{
				memcpy (chan->kpx_frag_send_buf, rel_buf, (size_t)rel_len);
				chan->last_reliable_sequence = seq;
			}
			if (length > 0 && data)
				memcpy (chan->kpx_frag_send_buf + rel_len, data, (size_t)length);

			chan->outgoing_sequence++;
			chan->last_sent = curtime;
			chan->incoming_reliable_sent = chan->incoming_reliable_sequence;

			w1 = (seq & 0x3FFFFFFFu) | NETCHAN_FRAG_BIT | ((unsigned)send_reliable << 31);
			w2 = (chan->incoming_sequence & 0x3FFFFFFFu) | ((unsigned)chan->incoming_reliable_sequence << 31);

			while (offset < total_len)
			{
				int chunk = total_len - offset;
				int more = 0;

				if (chunk > KPX_FRAG_MTU)
				{
					chunk = KPX_FRAG_MTU;
					more = 0x8000;
				}
				SZ_Init (&send, send_buf, sizeof(send_buf));
				MSG_WriteLong (&send, (int)w1);
				MSG_WriteLong (&send, (int)w2);
				if (chan->sock == NS_CLIENT)
					MSG_WriteShort (&send, (int)qport->value);
				MSG_WriteLong (&send, offset);
				MSG_WriteShort (&send, chunk | more);
				SZ_Write (&send, chan->kpx_frag_send_buf + offset, chunk);
				NET_SendPacket (chan->sock, send.cursize, send.data, chan->remote_address);
				offset += chunk;
			}

			if (showpackets->value)
			{
				Com_Printf ("send frag %4i : s=%i reliable=%i ack=%i rack=%i\n",
					total_len, seq, send_reliable ? chan->reliable_sequence : 0,
					chan->incoming_sequence, chan->incoming_reliable_sequence);
			}
			return;
		}
	}

// write the packet header
	SZ_Init (&send, send_buf, sizeof(send_buf));

	w1 = ( chan->outgoing_sequence & 0x3FFFFFFFu ) | ((unsigned)send_reliable<<31);
	w2 = ( chan->incoming_sequence & 0x3FFFFFFFu ) | ((unsigned)chan->incoming_reliable_sequence<<31);

	chan->outgoing_sequence++;
	chan->last_sent = curtime;
	chan->incoming_reliable_sent = chan->incoming_reliable_sequence;

	MSG_WriteLong (&send, w1);
	MSG_WriteLong (&send, w2);

	// send the qport if we are a client
	if (chan->sock == NS_CLIENT)
		MSG_WriteShort (&send, qport->value);

// copy the reliable message to the packet first
	if (send_reliable)
	{
		SZ_Write (&send, rel_buf, chan->reliable_length);
		// fast-downloads: the sequence of the packet that carries it (outgoing_sequence was counted up above), so a lost reliable message
		// is sent again as soon as a later packet is acknowledged without it, not one packet later. As the community patch's client.
		chan->last_reliable_sequence = chan->outgoing_sequence - 1;
	}
	
// add the unreliable part if space is available
	if (send.maxsize - send.cursize >= length)
		SZ_Write (&send, data, length);

// send the datagram
	NET_SendPacket (chan->sock, send.cursize, send.data, chan->remote_address);

	if (showpackets->value)
	{
		if (send_reliable)
			Com_Printf ("send %4i : s=%i reliable=%i ack=%i rack=%i\n"
				, send.cursize
				, chan->outgoing_sequence - 1
				, chan->reliable_sequence
				, chan->incoming_sequence
				, chan->incoming_reliable_sequence);
		else
			Com_Printf ("send %4i : s=%i ack=%i rack=%i\n"
				, send.cursize
				, chan->outgoing_sequence - 1
				, chan->incoming_sequence
				, chan->incoming_reliable_sequence);
	}
}

/*
=================
Netchan_Process

called when the current net_message is from remote_address
modifies net_message so that it points to the packet payload
=================
*/
qboolean Netchan_Process (netchan_t *chan, sizebuf_t *msg)
{
	unsigned	sequence, sequence_ack;
	unsigned	reliable_ack, reliable_message;
	qboolean	is_frag;

// get sequence numbers		
	MSG_BeginReading (msg);
	sequence = MSG_ReadLong (msg);
	sequence_ack = MSG_ReadLong (msg);

	// skip the qport if we are a server (SV_ReadPackets has read it already)
	if (chan->sock == NS_SERVER)
		MSG_ReadShort (msg);

	reliable_message = sequence >> 31;
	reliable_ack = sequence_ack >> 31;
	is_frag = (sequence & NETCHAN_FRAG_BIT) != 0;

	sequence &= 0x3FFFFFFFu;
	sequence_ack &= 0x3FFFFFFFu;	

	if (showpackets->value)
	{
		if (reliable_message)
			Com_Printf ("recv %4i : s=%i%s reliable=%i ack=%i rack=%i\n"
				, msg->cursize
				, sequence
				, is_frag ? "(frag)" : ""
				, chan->incoming_reliable_sequence ^ 1
				, sequence_ack
				, reliable_ack);
		else
			Com_Printf ("recv %4i : s=%i%s ack=%i rack=%i\n"
				, msg->cursize
				, sequence
				, is_frag ? "(frag)" : ""
				, sequence_ack
				, reliable_ack);
	}

//
// discard stale or duplicated packets
//
	if (sequence <= (unsigned)chan->incoming_sequence)
	{
		// fast-downloads: a late or repeated unreliable packet of the client whose first message is a download chunk is still used (the
		// chunk code drops duplicates); the original game threw it away and the chunk was asked for again. As the community
		// patch's client. The sequence state is not touched.
		if (!is_frag && chan->sock == NS_CLIENT && !reliable_message && msg->readcount < msg->cursize
			&& (msg->data[msg->readcount] == svc_pushdownload || msg->data[msg->readcount] == svc_xdownload))
		{
			if (showdrop->value)
				Com_Printf ("Recovered out of order download packet\n");
			chan->dropped = 0;
			return true;
		}
		if (showdrop->value)
			Com_Printf ("%s:Out of order packet %i at %i\n"
				, NET_AdrToString (chan->remote_address)
				,  sequence
				, chan->incoming_sequence);
		return false;
	}

	if (is_frag)
	{
		unsigned		frag_off;
		unsigned short	frag_hdr;
		unsigned		max_len;
		int				frag_len;
		qboolean		more;

		if (!chan->kpx_frag_enabled || !chan->kpx_frag_recv_buf)
			return false;

		/* Step 6.6: expire stale partial reassembly (> 5000 ms) so packet loss across
		 * a server reload/restart cannot wedge subsequent fragmented frames. */
		if (chan->kpx_frag_recv_seq != 0 && curtime - chan->kpx_frag_start_ms > 5000)
		{
			chan->kpx_frag_recv_seq = 0;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			chan->kpx_frag_start_ms = 0;
		}

		/* Step 6.6: bounds-check 6-byte fragment header (4B offset + 2B len|more) BEFORE reading. */
		if (msg->readcount + 6 > msg->cursize)
		{
			if (showdrop->value)
				Com_Printf ("%s:Truncated fragment header\n", NET_AdrToString (chan->remote_address));
			chan->kpx_frag_recv_seq = 0;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			chan->kpx_frag_start_ms = 0;
			return false;
		}

		frag_off = (unsigned)MSG_ReadLong (msg);
		frag_hdr = (unsigned short)MSG_ReadShort (msg);
		frag_len = (int)(frag_hdr & 0x7FFFu);
		more = (frag_hdr & 0x8000u) != 0;
		max_len = (chan->kpx_max_msglen > 0) ? (unsigned)chan->kpx_max_msglen : 0u;

		/* Step 6.6: overflow-proof offset/length validation. */
		if (frag_len <= 0 || msg->readcount + frag_len > msg->cursize
			|| frag_off > max_len || (unsigned)frag_len > max_len - frag_off)
		{
			if (showdrop->value)
				Com_Printf ("%s:Bad fragment header\n", NET_AdrToString (chan->remote_address));
			chan->kpx_frag_recv_seq = 0;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			chan->kpx_frag_start_ms = 0;
			return false;
		}

		if (sequence != chan->kpx_frag_recv_seq)
		{
			chan->kpx_frag_recv_seq = sequence;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			chan->kpx_frag_start_ms = curtime;
			chan->kpx_frag_recv_reliable = reliable_message ? true : false;
		}

		if (frag_off < (unsigned)chan->kpx_frag_recv_len)
			return false;	/* duplicate fragment */

		if (frag_off != (unsigned)chan->kpx_frag_recv_len)
		{
			if (showdrop->value)
				Com_Printf ("%s:Out-of-order fragment (%u != %i)\n", NET_AdrToString (chan->remote_address), frag_off, chan->kpx_frag_recv_len);
			chan->kpx_frag_recv_seq = 0;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			chan->kpx_frag_start_ms = 0;
			return false;
		}

		/* Step 6.6: reject reassembly exceeding 64 fragments. */
		if (chan->kpx_frag_recv_count >= 64)
		{
			if (showdrop->value)
				Com_Printf ("%s:Too many fragments (>64)\n", NET_AdrToString (chan->remote_address));
			chan->kpx_frag_recv_seq = 0;
			chan->kpx_frag_recv_len = 0;
			chan->kpx_frag_recv_count = 0;
			chan->kpx_frag_start_ms = 0;
			return false;
		}

		memcpy (chan->kpx_frag_recv_buf + frag_off, msg->data + msg->readcount, (size_t)frag_len);
		chan->kpx_frag_recv_len += frag_len;
		chan->kpx_frag_recv_count++;

		if (more)
			return false;

		chan->dropped = sequence - (chan->incoming_sequence + 1);
		if (chan->dropped > 0 && showdrop->value)
		{
			Com_Printf ("%s:Dropped %i packets at %i\n"
				, NET_AdrToString (chan->remote_address)
				, chan->dropped
				, sequence);
		}
		if (reliable_ack == (unsigned)chan->reliable_sequence)
			chan->reliable_length = 0;

		chan->incoming_sequence = sequence;
		chan->incoming_acknowledged = sequence_ack;
		chan->incoming_reliable_acknowledged = reliable_ack;
		if (reliable_message)
			chan->incoming_reliable_sequence ^= 1;
		chan->last_received = curtime;

		msg->data = chan->kpx_frag_recv_buf;
		msg->maxsize = chan->kpx_max_msglen;
		msg->cursize = chan->kpx_frag_recv_len;
		msg->readcount = 0;
		chan->kpx_frag_recv_seq = 0;
		chan->kpx_frag_recv_count = 0;
		chan->kpx_frag_start_ms = 0;
		return true;
	}

	if (chan->kpx_frag_recv_seq != 0 && curtime - chan->kpx_frag_start_ms > 5000)
	{
		chan->kpx_frag_recv_seq = 0;
		chan->kpx_frag_recv_len = 0;
		chan->kpx_frag_recv_count = 0;
		chan->kpx_frag_start_ms = 0;
	}

//
// dropped packets don't keep the message from being used
//
	chan->dropped = sequence - (chan->incoming_sequence+1);
	if (chan->dropped > 0)
	{
		if (showdrop->value)
			Com_Printf ("%s:Dropped %i packets at %i\n"
			, NET_AdrToString (chan->remote_address)
			, chan->dropped
			, sequence);
	}

//
// if the current outgoing reliable message has been acknowledged
// clear the buffer to make way for the next
//
	if (reliable_ack == chan->reliable_sequence)
		chan->reliable_length = 0;	// it has been received
	
//
// if this message contains a reliable message, bump incoming_reliable_sequence 
//
	chan->incoming_sequence = sequence;
	chan->incoming_acknowledged = sequence_ack;
	chan->incoming_reliable_acknowledged = reliable_ack;
	if (reliable_message)
	{
		chan->incoming_reliable_sequence ^= 1;
	}

//
// the message can now be read from the current message pointer
//
	chan->last_received = curtime;

	return true;
}

