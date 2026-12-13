// OP-1 Field open-field: MIDI Song Player 1.6.2 (SMF notes, multi-track and tempo map).
// See README for the limits of the Level-5 sequencer interface.
#include "build_r3_card.h"
#include "midi_core.h"


typedef unsigned int u32;
typedef unsigned char u8;
enum { FOLDER=0, ASK=0, NAME_BYTES=40, INPUT_BYTES=36, FRAME_BYTES=40 };
enum { STOPPED=0, PLAYING=1, PAUSED=2, FINISHED=3, PLAYLIST_GAP=4 };

extern "C" const Op1fCard op1f_card_midiplayer OP1F_NAMED("op1f_card_midiplayer");

// Grow-on-demand buffers. A failed allocation is reported, not silently truncated.
static u8 data_storage[512u*1024u];
static u8 *data=data_storage;
static u32 data_capacity=0;
static MidiEvent song_storage[16384u];
static MidiEvent *song=song_storage;
static u32 event_capacity=0;
static MidiInfo info;
static char list_storage[32768u];
static char *all_names=list_storage;
static u32 list_capacity=0;
static char names_storage[512u][NAME_BYTES];
static char (*names)[NAME_BYTES]=names_storage;
static u32 name_capacity=0;
static char current[NAME_BYTES];
static char text[64];
static u32 file_count=0,index=0;
static volatile u32 mode=STOPPED, seq_enabled=0, loaded=0;
static volatile u32 stop_request=0, click_request=0;
static volatile int turn_total=0, transpose_total=0, speed_total=0;
// Yellow jog: FF/RWD in PLAY; next/previous real note onset in PAUSE.
static volatile int seek_turn_total=0;
static volatile u32 view_clicks=0;
static u32 seen_view_clicks=0;
static u32 piano_view=0; // 0 = piano roll, 1 = 88-key piano.
static volatile u32 zoom_clicks=0;
static u32 seen_zoom_clicks=0;
static u32 piano_autozoom=0;
static u32 roll_zoom=1; // 1x, 2x, 4x time scale
static u32 roll_track_filter=0; // 0=all, 1..tracks=MIDI track
// Autozoom boundaries are scanned once when loading a song, never during playback.
static int piano_low=21,piano_high=108;
// Audible step preview. Timers run while transport is PAUSED, without advancing it.
static u32 preview_left_us[128];
static u8 preview_sounding[128];
static volatile u32 preview_enabled=0;


static volatile u32 seen_click=0, seen_stop=0;
static int seen_turn=0, seen_transpose=0, seen_speed=0;
static int seen_seek=0;
static u32 cursor=0, elapsed_us=0, error=0;
// GUI-only precomputed note lengths; playback events remain unchanged.
static u32 roll_end_storage[16384u];
static u32 *roll_end_us=roll_end_storage;
static u32 roll_prev_storage[16384u];
static u32 *roll_prev=roll_prev_storage;
static u32 roll_top[16][128];
static u32 title_frames=0;
static u32 roll_low=48;
static u32 roll_rows=36; // Complete song pitch range, fixed until next song load.
static u8 active[128];
// MIDI Note-Off must match the track/channel/pitch that emitted Note-On.
// A single channel/pitch counter wrongly consumes notes from other tracks.
static u8 held_pitch[16][128]; // actual MIDI pitch, NOT pitch+1 (127 must fit)
static u8 held_count[16][128];
struct TrackHeld { u32 key; u8 count; }; // key=track/channel/pitch+1
static TrackHeld held_track[32768]; // max 16384 notes, <= 50% occupancy
static unsigned short held_used_slots[16384];
static u32 held_used_count=0;
static void clear_held_tracks(){
 for(u32 i=0;i<held_used_count;++i){
  u32 slot=held_used_slots[i];
  held_track[slot].key=0;
  held_track[slot].count=0;
 }
 held_used_count=0;
}
static u8 *track_held_count(u32 track,u32 channel,u32 note){
 u32 key=((track*16u+channel)*128u+note)+1u;
 u32 slot=(key*2654435761u)&32767u;
 for(u32 probes=0;probes<32768;++probes){
  if(held_track[slot].key==key)return &held_track[slot].count;
  if(!held_track[slot].key){
   if(held_used_count>=16384u)return 0;
   held_used_slots[held_used_count++]=(unsigned short)slot;
   held_track[slot].key=key;return &held_track[slot].count;
  }
  slot=(slot+1u)&32767u;
 }
 return 0;
}

static u8 seek_held_velocity[128];
static volatile u32 help_held=0;
static int transpose=0;
static volatile u32 speed_percent=100;
static volatile u32 loop_enabled=0;
static u32 started=0, ready=0, old_disk=0, old_page=0;
static u32 pending_refresh=1;
static u32 color_by_track=0;
// Velocity mixer: values are percentages, applied at note-on only.
static volatile u32 master_velocity=100;
static volatile u32 channel_velocity[16]={100,100,100,100,100,100,100,100,
 100,100,100,100,100,100,100,100};
static u32 track_velocity_storage[256u];
static u32 *track_velocity=track_velocity_storage;
static u8 channel_used[16];
static u32 channel_ids[16];
static u32 channel_count=0, track_count_used=0;
// Persistent ordered playlist (filenames are stored, not volatile file indices).
static char playlist[128][NAME_BYTES];
static char playlist_text[128u*NAME_BYTES];
static u32 playlist_count=0, playlist_pos=0, playlist_active=0, playlist_shuffle=0;
static u8 playlist_order[128];
static u32 playlist_step=0;
static u32 playlist_loaded=0, playlist_dirty=0;
static volatile int song_turn_total=0;
static int seen_song_turn=0;
static volatile u32 playlist_advance=0;
// The shown callback cannot issue MIDI: request STOP and let tick do it.
// Frame-to-tick handshake prevents reading files while a tick touches song[].
static volatile u32 load_barrier=0; // 0=running, 1=stop requested, 2=tick quiesced
static u32 pending_jump_file=0,pending_jump_step=0,pending_jump_was_playing=0;

static u32 playlist_gap_left_us=0;
static const u32 PLAYLIST_GAP_US=2000000u;
static u32 shuffle_seed=0x5EED1234u;

// Menu selection is updated in frame, button requests are posted from input.
enum { MENU_CLOSED=0, MENU_MAIN=1, MENU_FILES=2, MENU_VELOCITY=3,
 MENU_TRACKS=4, MENU_CHANNELS=5, MENU_PLAYBACK=6, MENU_DISPLAY=7, MENU_PLAYLIST=8 };
static u32 menu=MENU_CLOSED, menu_selection=0, menu_edit=0;
static volatile u32 menu_clicks=0;
static u32 seen_menu_clicks=0;
static volatile int menu_turn_total=0;
static int seen_menu_turn=0;

static void str_copy(char *to,const char *from,u32 room) {
 if(!room)return;
 u32 n=0;while(n+1<room && from[n]){to[n]=from[n];++n;}
 to[n]=0;
}
static int str_equal(const char *a,const char *b) {
 while(*a && *b){if(*a++!=*b++)return 0;}
 return *a==*b;
}
static int midi_name(const char *s) {
 u32 n=0;while(s[n] && n<NAME_BYTES)++n;
 if(n<5 || n>=NAME_BYTES || s[n-4]!='.')return 0;
 char a=s[n-3],b=s[n-2],c=s[n-1];
 if(a>='A'&&a<='Z')a+=32;
 if(b>='A'&&b<='Z')b+=32;
 if(c>='A'&&c<='Z')c+=32;
 return a=='m' && b=='i' && c=='d';
}
static u32 divide_u32(u32 value,u32 denominator,u32 *remainder) {
 u32 result=0,rem=0;
 for(int bit=31;bit>=0;--bit){
  rem=(rem<<1)|((value>>bit)&1u);
  if(rem>=denominator){rem-=denominator;result|=1u<<bit;}
 }
 if(remainder)*remainder=rem;
 return result;
}
static u32 put_number(char* out,u32 room,u32 value) {
 if(room<2)return 0;
 char digits[11];u32 n=0;
 do {
      u32 rem=0;
      u32 q=divide_u32(value,10,&rem);
      digits[n++]=(char)('0'+rem);value=q;
 }while(value && n<sizeof digits);
 u32 k=0;while(n && k+1<room)out[k++]=digits[--n];out[k]=0;return k;
}
static int clamped(int value,int lo,int hi){return value<lo?lo:value>hi?hi:value;}

// Open-Field level 5 exports no allocator. Use bounded static storage.
// A request beyond the actual pool returns a visible error instead of
 // overflowing the buffer or linking to an unavailable libc realloc.
static int grow_bytes(u8 **ptr,u32 *cap,u32 request) {
 if(*ptr==(u8*)list_storage) {
  if(request>sizeof list_storage)return 0;
 } else if(*ptr==data_storage) {
  if(request>sizeof data_storage)return 0;
 } else return 0;
 *cap=request;
 return 1;
}
static int grow_names(u32 want) {
 if(want>512u)return 0;
 name_capacity=want;
 return 1;
}
static int grow_events(u32 capacity) {
 if(capacity>16384u)return 0;
 event_capacity=capacity;
 return 1;
}
static int grow_roll(u32 count) {
 return count<=16384u;
}
static void playlist_read();
static void scan() {
 char previous[NAME_BYTES];str_copy(previous,current,sizeof previous);
 // The listing API has no documented cursor: retry larger output buffers.
 if(!list_capacity && !grow_bytes((u8**)&all_names,&list_capacity,4096u)){
  error=111;file_count=0;return;
 }
 int got=-1;
 for(unsigned retry=0;retry<12;++retry){
  got=op1f_list(&op1f_card_midiplayer,FOLDER,all_names,list_capacity);
  if(got>=0 || got!=-2)break;
  if(list_capacity>0x7fffffffu/2u ||
     !grow_bytes((u8**)&all_names,&list_capacity,list_capacity*2u))break;
 }
 if(got<0){error=100u+(u32)(-got);file_count=0;return;}
 file_count=0;u32 at=0;
 for(int i=0;i<got;++i){
  if(at>=list_capacity)break;
  u32 n=0;while(at+n<list_capacity && all_names[at+n])++n;
  if(at+n>=list_capacity)break;
  if(n<NAME_BYTES && midi_name(&all_names[at])){
   if(!grow_names(file_count+1u)){error=111;file_count=0;return;}
   str_copy(names[file_count++],&all_names[at],NAME_BYTES);
  }
  at+=n+1;
 }
 if(!playlist_loaded)playlist_read();
 index=0;
 for(u32 i=0;i<file_count;++i)if(str_equal(names[i],previous)){index=i;break;}
 error=file_count?0u:20u;
}
// Playlist file format: one exact MIDI filename per line; readable by users in disk mode.
// This folder is already assigned to the pack; writes happen ONLY on frame thread.
static int playlist_find(const char *filename){
 for(u32 i=0;i<playlist_count;++i)if(str_equal(playlist[i],filename))return (int)i;
 return -1;
}
static void playlist_read(){
 playlist_loaded=1;playlist_count=0;
 int size=op1f_read(&op1f_card_midiplayer,FOLDER,"playlist.txt",playlist_text,sizeof playlist_text);
 if(size<=0)return;
 u32 k=0;
 for(int i=0;i<size && playlist_count<128u;){
  u32 n=0;
  while(i<size && playlist_text[i]!='\n' && playlist_text[i]!='\r'){
   if(n+1<NAME_BYTES)playlist[playlist_count][n++]=playlist_text[i];
   ++i;
  }
  playlist[playlist_count][n]=0;
  while(i<size && (playlist_text[i]=='\n'||playlist_text[i]=='\r'))++i;
  if(n && midi_name(playlist[playlist_count]))++playlist_count;
  ++k;
 }
}
static void playlist_save(){
 if(!playlist_dirty)return;
 u32 len=0;
 for(u32 i=0;i<playlist_count;++i){
  const char* name=playlist[i];
  for(u32 j=0;name[j] && len+2<sizeof playlist_text;++j)playlist_text[len++]=name[j];
  playlist_text[len++]='\n';
 }
 int result=op1f_write(&op1f_card_midiplayer,FOLDER,"playlist.txt",playlist_text,len);
 if(result>=0)playlist_dirty=0;
}
static void playlist_make_order(){
 for(u32 i=0;i<playlist_count;++i)playlist_order[i]=(u8)i;
 if(playlist_shuffle){
  for(u32 i=playlist_count;i>1;--i){
   shuffle_seed=shuffle_seed*1664525u+1013904223u;
   u32 j=shuffle_seed%i;
   u8 temp=playlist_order[i-1u];
   playlist_order[i-1u]=playlist_order[j];playlist_order[j]=temp;
  }
 }
 playlist_step=0;
 playlist_pos=playlist_count?playlist_order[0]:0;
}
static int playlist_lookup(u32 pos,u32 *file_index){
 if(pos>=playlist_count)return 0;
 for(u32 i=0;i<file_count;++i)
  if(str_equal(names[i],playlist[pos])){*file_index=i;return 1;}
 return 0;
}
// Called only from frame after parsing, never from the sequencer tick.
// Each note-on is linked to its matching note-off (per channel and pitch).
static void prepare_roll() {
 for(u32 ch=0;ch<16;++ch)
  for(u32 n=0;n<128;++n)roll_top[ch][n]=0;
 for(u32 i=0;i<info.count;++i){
  roll_prev[i]=0;
  roll_end_us[i]=song[i].due_us;
  const MidiEvent* e=&song[i];
  if(e->kind==MIDI_NOTE_ON){
   roll_prev[i]=roll_top[e->channel][e->note];
   roll_top[e->channel][e->note]=i+1u;
  }else if(e->kind==MIDI_NOTE_OFF){
   // Match Note-Off to its own track, not another track on the same
   // channel and pitch. The stack is traversed only for overlapping notes.
   u32 top=roll_top[e->channel][e->note],prior=0;
   while(top){
    u32 on=top-1u;
    if(song[on].track==e->track){
     roll_end_us[on]=e->due_us;
     if(prior)roll_prev[prior-1u]=roll_prev[on];
     else roll_top[e->channel][e->note]=roll_prev[on];
     break;
    }
    prior=top;top=roll_prev[on];
   }
  }
 }
 // Unclosed notes are drawn as short bars, never infinitely long.
 for(u32 ch=0;ch<16;++ch)
  for(u32 n=0;n<128;++n){
   u32 top=roll_top[ch][n];
   while(top){
    u32 on=(u32)top-1u;
    u32 start=song[on].due_us;
    roll_end_us[on]=(start<=0xffffffffu-200000u)?start+200000u:start;
    top=roll_prev[on];
   }
  }
}

static int piano_is_black(u32 note);
static void choose_piano_range() {
 int low=108,high=21,found=0;
 for(u32 i=0;i<info.count;++i){
  const MidiEvent* e=&song[i];
  if(e->kind!=MIDI_NOTE_ON)continue;
  int n=(int)e->note;
  if(n<21 || n>108)continue;
  if(n<low)low=n;
  if(n>high)high=n;
  found=1;
 }
 if(!found){piano_low=21;piano_high=108;return;}
 // Four semitones of margin; boundaries fixed for the duration of this song.
 low=clamped(low-4,21,108);
 high=clamped(high+4,21,108);
 // At least an octave and a half, to retain a playable keyboard shape.
 if(high-low<18){
  int missing=18-(high-low);
  low=clamped(low-missing/2,21,108);
  high=clamped(low+18,21,108);
  low=clamped(high-18,21,108);
 }
 // Always start and end on white keys, to keep natural keyboard edges.
 while(low>21 && piano_is_black((u32)low))--low;
 while(high<108 && piano_is_black((u32)high))++high;
 piano_low=low;piano_high=high;
}

static void choose_roll_range() {
 int low=127, high=0, found=0;
 for(u32 i=0;i<info.count;++i){
  const MidiEvent* e=&song[i];
  if(e->kind!=MIDI_NOTE_ON)continue;
  int pitch=(int)e->note+transpose;
  if(pitch<0 || pitch>127)continue;
  if(pitch<low)low=pitch;
  if(pitch>high)high=pitch;
  found=1;
 }
 if(!found){roll_low=48;roll_rows=36;return;}
 // Show all playable pitches in the song, with two semitones of margin.
 low=clamped(low-2,0,127);
 high=clamped(high+2,0,127);
 if(high-low+1<36){
  int extra=36-(high-low+1);
  low=clamped(low-extra/2,0,128-36);
  high=low+35;
 }
 roll_low=(u32)low;
 roll_rows=(u32)(high-low+1);
}
static void load_song() {
 if(mode==PLAYING || mode==PAUSED)return;
 loaded=0;cursor=0;elapsed_us=0;
 if(!file_count){error=20;return;}
 str_copy(current,names[index],sizeof current);title_frames=0;
 if(!data_capacity && !grow_bytes(&data,&data_capacity,65536u)){
  error=111;return;
 }
 int n=-1;
 for(unsigned retry=0;retry<12;++retry){
  n=op1f_read(&op1f_card_midiplayer,FOLDER,current,data,data_capacity);
  if(n>=0)break;
  // The documented too-small-buffer code is -2; other errors must not
  // trigger unbounded allocations.
  if(n!=-2 || data_capacity>0x7fffffffu/2u ||
    !grow_bytes(&data,&data_capacity,data_capacity*2u))break;
 }
 if(n<0){error=30u+(u32)(-n);return;}
 if(!event_capacity && !grow_events(16384u)){error=111;return;}
 MidiInfo result;
 for(;;){
  if(midi_parse(data,(u32)n,song,event_capacity,&result))break;
  if(result.error!=MIDI_EVENTS_FULL){error=40u+result.error;return;}
  if(event_capacity>0x7fffffffu/2u ||
    !grow_events(event_capacity*2u)){error=111;return;}
 }
 if(!grow_roll(result.count)){error=111;return;}
 info=result;error=0;loaded=1;title_frames=0;
 if(info.tracks>0x7fffffffu/sizeof(u32)){error=111;loaded=0;return;}
 if(info.tracks>256u){error=111;loaded=0;return;}
 for(u32 i=0;i<info.tracks;++i)track_velocity[i]=100;
 for(u32 ch=0;ch<16;++ch){channel_used[ch]=0;channel_velocity[ch]=100;}
 channel_count=0;
 for(u32 i=0;i<info.count;++i)
  if(song[i].kind==MIDI_NOTE_ON)channel_used[song[i].channel]=1;
 for(u32 ch=0;ch<16;++ch)if(channel_used[ch])channel_ids[channel_count++]=ch;
 track_count_used=info.tracks;
 master_velocity=100;menu_selection=0;menu_edit=0;
 prepare_roll();
 choose_piano_range();
 choose_roll_range();
 // A previously selected track number must not refer to an absent track.
 if(roll_track_filter>info.tracks)roll_track_filter=0;
}
static void clear_preview() {
 for(u32 n=0;n<128;++n){
  if(preview_sounding[n])op1f_note_off(&op1f_card_midiplayer,n,0);
  preview_sounding[n]=0;
  preview_left_us[n]=0;
 }
 preview_enabled=0;
}
static void stop_active() {
 clear_preview();
 for(u32 i=0;i<128;++i){
  if(active[i]){
   active[i]=0;
   op1f_note_off(&op1f_card_midiplayer,i,0);
  }
 }
 for(u32 ch=0;ch<16;++ch)
  for(u32 n=0;n<128;++n){
   held_pitch[ch][n]=0;
   held_count[ch][n]=0;
  }
 clear_held_tracks();
}
// Seek safely resets sounding notes and reconstructs currently sustained notes.
// A note whose ON is at target is included; its matching OFF at target is also
// included, so fast scrubbing never leaves a hanging note.
static void seek_to(u32 target,int audible) {
 if(!loaded)return;
 if(target>info.duration_us)target=info.duration_us;
 stop_active();
 elapsed_us=target;
 cursor=0;
 for(u32 i=0;i<info.count;++i){
  const MidiEvent* e=&song[i];
  if(e->due_us>target)break;
  cursor=i+1u;
  if(e->kind==MIDI_TEMPO || e->note>127 || e->channel>15)continue;
  u32 ch=e->channel,n=e->note;
  if(e->kind==MIDI_NOTE_ON){
   int p=(int)n+transpose;
   if(p<0||p>127)continue;
   if(!held_count[ch][n])held_pitch[ch][n]=(u8)p;
   u32 sounded=(u32)held_pitch[ch][n];
   u8* tc=track_held_count(e->track,ch,n);
   if(tc && *tc<255)++*tc;
   if(held_count[ch][n]<255)++held_count[ch][n];
   if(active[sounded]<255)++active[sounded];
   seek_held_velocity[sounded]=e->velocity;
  }else if(held_count[ch][n]){
   u8* tc=track_held_count(e->track,ch,n);
   if(!tc || !*tc)continue;
   --*tc;
   u32 sounded=(u32)held_pitch[ch][n];
   --held_count[ch][n];
   if(active[sounded])--active[sounded];
  }
 }
 if(audible){
  for(u32 p=0;p<128;++p)if(active[p])
   op1f_note_on(&op1f_card_midiplayer,p,seek_held_velocity[p],0);
 }
}

// Preview sustained notes and the new notes of the selected onset. The actual
// MIDI note-off timestamps govern playback, not an arbitrary fixed 16th note.
// Keep PAUSE and elapsed_us unchanged while the preview naturally expires.
static void preview_step(u32 target) {
 if(!loaded)return;
 clear_preview();
 // Reconstruct LED state at target but do not sound through seek_to.
 seek_to(target,0);
 for(u32 i=0;i<info.count;++i){
  const MidiEvent* e=&song[i];
  if(e->due_us>target)break;
  if(e->kind!=MIDI_NOTE_ON || roll_end_us[i]<=target)continue;
  int pitch=(int)e->note+transpose;
  if(pitch<0 || pitch>127)continue;
  u32 p=(u32)pitch;
  u32 remain=roll_end_us[i]-target;
  if(remain>preview_left_us[p])preview_left_us[p]=remain;
  // Use the same velocity multipliers as normal playback.
  u32 v=(u32)clamped((int)divide_u32((u32)e->velocity*master_velocity*
           track_velocity[e->track]*channel_velocity[e->channel]+500000u,
           1000000u,0),0,127);
  if(!preview_sounding[p] && v && op1f_note_on(&op1f_card_midiplayer,p,v,0))
   preview_sounding[p]=1;
 }
 preview_enabled=1;
}
static void advance_preview(u32 delta_us){
 if(!preview_enabled)return;
 int any=0;
 for(u32 n=0;n<128;++n){
  if(!preview_sounding[n])continue;
  if(delta_us>=preview_left_us[n]){
   op1f_note_off(&op1f_card_midiplayer,n,0);
   preview_sounding[n]=0;
   preview_left_us[n]=0;
  }else{
   preview_left_us[n]-=delta_us;
   any=1;
  }
 }
 if(!any)preview_enabled=0;
}

// A step is one distinct NOTE-ON timestamp, not a quantized 16th note.
// Simultaneous chord notes are one step. Tempo changes are already in due_us.
static u32 next_note_time(u32 at,int direction) {
 if(!loaded)return at;
 if(direction>0){
  for(u32 i=0;i<info.count;++i)
   if(song[i].kind==MIDI_NOTE_ON && song[i].due_us>at)
    return song[i].due_us;
  return at;
 }
 for(u32 i=info.count;i>0;){
  --i;
  if(song[i].kind==MIDI_NOTE_ON && song[i].due_us<at)
   return song[i].due_us;
 }
 return at;
}

static void process_jog() {
 int turns=seek_turn_total-seen_seek;
 seen_seek=seek_turn_total;
 if(!loaded || !turns)return;
 // Limit total work on a burst of encoder interrupts.
 turns=clamped(turns,-32,32);
 if(mode==PAUSED){
  u32 target=elapsed_us;
  for(int n=turns<0?-turns:turns;n>0;--n)
   target=next_note_time(target,turns>0?1:-1);
  preview_step(target); // Step now sounds; PAUSE and the position remain fixed
 }else if(mode==PLAYING){
  u32 target=elapsed_us;
  for(int n=turns<0?-turns:turns;n>0;--n){
   if(turns>0){
    if(info.duration_us-target<5000000u)target=info.duration_us;
    else target+=5000000u;
   }else target=(target<5000000u)?0u:target-5000000u;
  }
  seek_to(target,1);
 }
}

static u32 change_events() {
 u32 click=click_request,stop=stop_request;
 if(stop!=seen_stop){
  seen_stop=stop;seen_click=click;
  stop_active();mode=STOPPED;cursor=0;elapsed_us=0;
  playlist_gap_left_us=0;playlist_advance=0;playlist_active=0;return 1;
 }
 if(click!=seen_click){
  seen_click=click;
  if(mode==PLAYING){stop_active();mode=PAUSED;return 1;}
  if(!loaded)return 1;
  if(mode==STOPPED || mode==FINISHED){cursor=0;elapsed_us=0;stop_active();}
  if(mode==PAUSED)seek_to(elapsed_us,1); // restore held notes on resume
  mode=PLAYING;return 1;
 }
 return 0;
}
extern "C" void midiplayer_run(unsigned host,unsigned how) OP1F_NAMED("midiplayer_run");
extern "C" void midiplayer_run(unsigned host,unsigned how) {
 if(host!=0)return;
 u32 was=op1f_mask();
 seq_enabled=(how==(unsigned)OP1F_RUN_ON)?1u:0u;
 if(!seq_enabled){mode=STOPPED;cursor=0;elapsed_us=0;
  for(u32 i=0;i<128;++i)active[i]=0;
  for(u32 ch=0;ch<16;++ch)
   for(u32 n=0;n<128;++n){
    held_pitch[ch][n]=0;
    held_count[ch][n]=0;
   }
  clear_held_tracks();
  playlist_active=0;playlist_gap_left_us=0;playlist_advance=0;
 }else{mode=STOPPED;cursor=0;elapsed_us=0;}
 load_barrier=0;
 seen_click=click_request;seen_stop=stop_request;
 op1f_unmask(was);
 // The open-field base ends the pack's sounding notes after RUN_STOP.
}
extern "C" void midiplayer_tick(const Op1fTick* now) OP1F_NAMED("midiplayer_tick");
extern "C" void midiplayer_tick(const Op1fTick* now) {
 if(now->bytes<32 || now->host!=0 || !seq_enabled)return;
 if(load_barrier==1){
  stop_active();mode=STOPPED;cursor=0;elapsed_us=0;
  playlist_gap_left_us=0;load_barrier=2;
  return;
 }
 // Always honor STOP, even if not PLAYING (including silent gap).
 if(stop_request!=seen_stop){change_events();return;}
 if(load_barrier==2)return;
 // Advance audible step previews even if the song itself is paused.
 if(mode==PAUSED)advance_preview(now->us);
 // The two-second CD-style gap is an actual silent transport state.
 // Do not load a file or advance a MIDI cursor from this real-time callback.
 if(mode==PLAYLIST_GAP){
  // Only STOP can cancel the gap; PLAY/PAUSE must not restart the old song.
  if(stop_request!=seen_stop){change_events();return;}
  seen_click=click_request;
  if(playlist_gap_left_us<=now->us){
   playlist_gap_left_us=0;
   mode=FINISHED;
   ++playlist_advance;
  }else playlist_gap_left_us-=now->us;
  return;
 }
 process_jog();
 if(change_events()){
  if(mode!=PLAYING)return;
  // Starting or resuming: don't advance time until the next pulse.

 } else if(mode!=PLAYING)return;
 else {
  u32 delta=divide_u32(now->us*speed_percent,100u,0);
  if(now->us>=1000000u || delta>0xffffffffu-elapsed_us){
   stop_active();mode=FINISHED;return;
  }
  elapsed_us+=delta;
 }

 // A bounded dispatch limit prevents a pathological MIDI file blocking a tick.
 for(u32 n=0;n<64 && cursor<info.count;++n) {
  const MidiEvent* e=&song[cursor];
  if(e->due_us>elapsed_us)break;
  ++cursor;
  if(e->kind==MIDI_TEMPO)continue;
  if(e->note>127 || e->channel>15)continue;

  u32 ch=e->channel;
  u32 original=e->note;
  u32 p=0;

  if(e->kind==MIDI_NOTE_ON){
   int pitch=(int)original+transpose;
   if(pitch<0 || pitch>127)continue;

   p=(u32)pitch;

   if(e->track>=256)continue;
   // Held notes retain their sounding pitch even if transpose changes.
   if(held_count[ch][original])p=held_pitch[ch][original];
   else held_pitch[ch][original]=(u8)p;
   u32 vel=divide_u32((u32)e->velocity*master_velocity*
             track_velocity[e->track]*channel_velocity[ch]+500000u,1000000u,0);
   if(vel>127)vel=127;
   if(!vel)continue; // a zero-velocity mixer setting must not create held notes
   u8* tc=track_held_count(e->track,ch,original);
   if(!tc)continue;
   if(*tc<255)++*tc;
   if(held_count[ch][original]<255)++held_count[ch][original];
   // Open-Field refuses NOTE-ON for a note already sounding. Retrigger it.
   if(active[p])op1f_note_off(&op1f_card_midiplayer,p,0);
   if(op1f_note_on(&op1f_card_midiplayer,p,vel,0)){
    if(active[p]<255)++active[p];
   }
  }else{
   if(!held_count[ch][original])continue;
   u8* tc=track_held_count(e->track,ch,original);
   if(!tc || !*tc)continue;
   --*tc;
   p=held_pitch[ch][original];
   --held_count[ch][original];
   if(active[p] && --active[p]==0)
    op1f_note_off(&op1f_card_midiplayer,p,0);
  }
 }
 if(cursor>=info.count){
   stop_active();
   if(playlist_active && playlist_count){
    if(playlist_step+1u<playlist_count || loop_enabled){
     mode=PLAYLIST_GAP;
     playlist_gap_left_us=PLAYLIST_GAP_US;
    }else{
     playlist_active=0;
     mode=FINISHED;
    }
   }else if(loop_enabled){
    cursor=0;
    elapsed_us=0;
   }else{
    mode=FINISHED;
   }
  }
}
extern "C" void midiplayer_shown(unsigned where,unsigned how) OP1F_NAMED("midiplayer_shown");
extern "C" void midiplayer_shown(unsigned where,unsigned how){
 // Display visibility is NOT an indication of COM: SYNTH, TAPE and
 // other navigation hide the sequencer page too.  Do not STOP here.
 // Only an actual disk/COM transition (seen in midiplayer_frame) requests STOP.
 (void)where;
 (void)how;
}

extern "C" int midiplayer_input(const Op1fInput* e) OP1F_NAMED("midiplayer_input");
extern "C" int midiplayer_input(const Op1fInput* e){
 if(e->bytes<INPUT_BYTES || !e->mine)return 0;

 // HELP: press and hold.
 if(e->key==0u){
  if(e->what==(u32)OP1F_DOWN){
   help_held=1;
   return 1;
  }
  if(e->what==(u32)OP1F_UP){
   help_held=0;
   return 1;
  }
 }

 // The red encoder click is key 57 (not knob turn index 3).
 if(e->key==57u && e->what==(u32)OP1F_DOWN){++menu_clicks;return 1;}
 if(e->key==57u && e->what==(u32)OP1F_UP)return 1;
 if(e->what==(u32)OP1F_TURN){
  if(e->key==0){turn_total+=e->turn>>10;return 1;}
  if(e->key==1){
   if(menu==MENU_CLOSED){
    if(e->shift)song_turn_total+=e->turn>>10;
    else seek_turn_total+=e->turn>>10;
   }
   return 1;
  } // yellow jog / SHIFT+yellow jog
  if(e->key==2){speed_total+=e->turn>>10;return 1;} // gray/white: speed
  if(e->key==3){
   if(menu==MENU_CLOSED)transpose_total+=e->turn>>10;
   else menu_turn_total+=e->turn>>10;
   return 1;
  }
  return 0;
 }
 // Clicks on release: shifted keys arrive as OP1F_DOWN_SHIFT, not OP1F_DOWN.
 if(e->what==(u32)OP1F_DOWN || e->what==(u32)OP1F_DOWN_SHIFT){
  if(e->key==54){if(e->shift)++stop_request;else ++click_request;return 1;}
  if(e->key==55){
   if(e->shift){if(menu==MENU_CLOSED)++view_clicks;}
   else ++stop_request;
   return 1;
  } // Yellow press: STOP; SHIFT+yellow press: change view.
  if(e->key==56){
   if(menu==MENU_CLOSED){
    if(e->shift)++zoom_clicks;
    else loop_enabled=!loop_enabled;
   }
   return 1;
  } // Gray press: ONCE/LOOP; SHIFT+gray: FULL 88/AUTO ZOOM.
 }
 if(e->what==(u32)OP1F_UP && (e->key>=54 && e->key<=56))return 1;
 return 0;
}

// Row zero is always BACK inside submenus; MAIN starts with EXIT.
static u32 menu_rows() {
 if(menu==MENU_MAIN)return 6; // EXIT, FILES, VELOCITY, PLAYBACK, DISPLAY, PLAYLIST
 if(menu==MENU_FILES)return file_count+1u;
 if(menu==MENU_VELOCITY)return 4; // BACK, MASTER, BY TRACK, BY CHANNEL
 if(menu==MENU_TRACKS)return track_count_used+1u;
 if(menu==MENU_CHANNELS)return channel_count+1u;
 if(menu==MENU_PLAYBACK)return 4;
 if(menu==MENU_DISPLAY)return 6;
 if(menu==MENU_PLAYLIST)return 8+playlist_count;
 return 0;
}
static void menu_open(u32 where){menu=where;menu_selection=0;menu_edit=0;}
static void menu_back(){
 if(menu==MENU_TRACKS || menu==MENU_CHANNELS)menu_open(MENU_VELOCITY);
 else menu_open(MENU_MAIN);
}
static volatile u32* menu_value() {
 if(menu==MENU_VELOCITY && menu_selection==1)return &master_velocity;
 if(menu==MENU_TRACKS && menu_selection && menu_selection<=track_count_used)
  return (volatile u32*)&track_velocity[menu_selection-1u];
 if(menu==MENU_CHANNELS && menu_selection && menu_selection<=channel_count)
  return &channel_velocity[channel_ids[menu_selection-1u]];
 if(menu==MENU_PLAYBACK && menu_selection==1)return &loop_enabled;
 if(menu==MENU_PLAYBACK && menu_selection==2)return &speed_percent;
 return 0;
}
static void process_menu() {
 u32 clicks=menu_clicks-seen_menu_clicks;seen_menu_clicks=menu_clicks;
 int turn=menu_turn_total-seen_menu_turn;seen_menu_turn=menu_turn_total;
 if(menu==MENU_CLOSED){if(clicks)menu_open(MENU_MAIN);return;}
 if(turn){
  if(menu_edit){
   volatile u32 *v=menu_value();
   if(v){
    int lo=0,hi=200,step=5;
    if(menu==MENU_PLAYBACK){lo=menu_selection==1?0:50;hi=menu_selection==1?1:200;step=menu_selection==1?1:5;}
    *v=(u32)clamped((int)*v+turn*step,lo,hi);
   }else if(menu==MENU_PLAYBACK && menu_selection==3){
    transpose=clamped(transpose+turn,-24,24);
   }
  }else{
   u32 count=menu_rows();
   if(count)menu_selection=(u32)clamped((int)menu_selection+turn,0,(int)count-1);
  }
 }
 if(!clicks)return;
 if(menu_edit){menu_edit=0;return;}
 if(menu==MENU_MAIN){
  if(menu_selection==0)menu_open(MENU_CLOSED);
  else if(menu_selection==1)menu_open(MENU_FILES);
  else if(menu_selection==2)menu_open(MENU_VELOCITY);
  else if(menu_selection==3)menu_open(MENU_PLAYBACK);
  else if(menu_selection==4)menu_open(MENU_DISPLAY);
  else menu_open(MENU_PLAYLIST);
  return;
 }
 if(menu_selection==0){menu_back();return;}
 if(menu==MENU_VELOCITY){
  if(menu_selection==1)menu_edit=1;
  else if(menu_selection==2)menu_open(MENU_TRACKS);
  else menu_open(MENU_CHANNELS);
 }else if(menu==MENU_FILES){
  if(mode!=PLAYING && mode!=PAUSED && menu_selection-1u<file_count){
   index=menu_selection-1u;load_song();menu_open(MENU_MAIN);
  }
 }else if(menu==MENU_TRACKS || menu==MENU_CHANNELS){menu_edit=1;}
 else if(menu==MENU_PLAYBACK && menu_selection<=3)menu_edit=1;
 else if(menu==MENU_DISPLAY){
  if(menu_selection==1)color_by_track=!color_by_track;
  else if(menu_selection==2)piano_view=!piano_view;
  else if(menu_selection==3)piano_autozoom=!piano_autozoom;
  else if(menu_selection==4)roll_zoom=roll_zoom==4u?1u:roll_zoom*2u;
  else if(menu_selection==5)roll_track_filter=(roll_track_filter+1u)%(info.tracks+1u);
 }else if(menu==MENU_PLAYLIST){
  if(menu_selection==1){
   if(playlist_count<128 && playlist_find(current)<0){
    str_copy(playlist[playlist_count++],current,NAME_BYTES);playlist_dirty=1;
   }
  }else if(menu_selection==2){
   int pos=playlist_find(current);
   if(pos>=0){for(u32 i=(u32)pos;i+1<playlist_count;++i)
     str_copy(playlist[i],playlist[i+1],NAME_BYTES);
    --playlist_count;playlist_dirty=1;
    if(playlist_pos>=playlist_count)playlist_pos=0;
   }
  }else if(menu_selection==3 || menu_selection==4){
   int pos=playlist_find(current);
   if(pos>=0 && playlist_count>1){
    int next=pos+(menu_selection==3?-1:1);
    if(next>=0 && next<(int)playlist_count){
     char tmp[NAME_BYTES];str_copy(tmp,playlist[pos],NAME_BYTES);
     str_copy(playlist[pos],playlist[next],NAME_BYTES);
     str_copy(playlist[next],tmp,NAME_BYTES);
     playlist_dirty=1;
    }
   }
  }else if(menu_selection==5){
   if(playlist_count){u32 file_index=0;
    playlist_make_order();
    if(playlist_lookup(playlist_pos,&file_index)){
     pending_jump_file=file_index;pending_jump_step=0;
     pending_jump_was_playing=1;load_barrier=1;
     menu_open(MENU_CLOSED);
    }
   }
  }else if(menu_selection==6){playlist_shuffle=!playlist_shuffle;}
  else if(menu_selection==7){
   playlist_count=0;playlist_active=0;playlist_pos=0;playlist_step=0;playlist_dirty=1;
  }else if(menu_selection>=8 && menu_selection-8<playlist_count){
   u32 file_index=0;u32 pos=menu_selection-8;
   if(playlist_lookup(pos,&file_index)){
    playlist_make_order();
    u32 step=0;
    for(u32 j=0;j<playlist_count;++j)if(playlist_order[j]==pos){step=j;break;}
    pending_jump_file=file_index;pending_jump_step=step;
    pending_jump_was_playing=1;load_barrier=1;
    menu_open(MENU_CLOSED);
   }
  }
 }
}
static void append(char *dst,u32 room,const char *src){
 u32 i=0,j=0;while(i+1<room && dst[i])++i;
 while(i+1<room && src[j])dst[i++]=src[j++];
 dst[i]=0;
}
static void menu_item_name(u32 pos,char *out,u32 room){
 out[0]=0;
 if(menu!=MENU_MAIN && pos==0){str_copy(out,"BACK",room);return;}
 if(menu==MENU_MAIN){
  static const char *items[]={"EXIT","FILES","VELOCITY","PLAYBACK","DISPLAY","PLAYLIST"};
  str_copy(out,items[pos],room);return;
 }
 if(menu==MENU_FILES){str_copy(out,names[pos-1u],room);return;}
 if(menu==MENU_VELOCITY){
  static const char *items[]={"BACK","MASTER","BY TRACK","BY CHANNEL"};
  str_copy(out,items[pos],room);return;
 }
 if(menu==MENU_TRACKS){
  str_copy(out,"TRACK ",room);char num[12];put_number(num,sizeof num,pos);
  append(out,room,num);return;
 }
 if(menu==MENU_CHANNELS){
  str_copy(out,"CH ",room);char num[12];put_number(num,sizeof num,channel_ids[pos-1u]+1u);
  append(out,room,num);return;
 }
 if(menu==MENU_PLAYBACK){
  static const char *items[]={"BACK","LOOP","SPEED","TRANSPOSE"};
  str_copy(out,items[pos],room);return;
 }
 if(menu==MENU_DISPLAY){
  static const char* ops[]={"BACK","COLOR BY TRACK","88-KEY PIANO","PIANO AUTOZOOM","ROLL TIME ZOOM","ROLL TRACK"};
  str_copy(out,ops[pos],room);return;
 }
 if(menu==MENU_PLAYLIST){
  static const char* ops[]={"BACK","ADD CURRENT","REMOVE CURRENT","MOVE UP","MOVE DOWN","PLAY ALL","SHUFFLE","CLEAR ALL"};
  if(pos<8)str_copy(out,ops[pos],room);
  else str_copy(out,playlist[pos-8],room);
  return;
 }
}
static void label(void*,int,int,const char*,unsigned,int);
static void draw_menu(void *c,u32 bg,u32 panel,u32 white,u32 grey,u32 red,u32 green){
 op1f_paint_box(c,0,0,480,240,bg);
 const char *header=menu==MENU_MAIN?"MAIN MENU":menu==MENU_FILES?"FILES":
  menu==MENU_VELOCITY?"VELOCITY":menu==MENU_TRACKS?"VELOCITY / TRACK":
  menu==MENU_CHANNELS?"VELOCITY / CHANNEL":menu==MENU_PLAYBACK?"PLAYBACK":menu==MENU_PLAYLIST?"PLAYLIST":"DISPLAY";
 label(c,16,10,header,white,2);
 op1f_paint_box(c,16,36,448,1,panel);
 u32 rows=menu_rows();
 u32 top=menu_selection>=5?menu_selection-4:0;
 if(rows<=6)top=0;
 else if(top+6>rows)top=rows-6;
 for(u32 row=top;row<rows && row<top+6;++row){
  int y=44+(int)(row-top)*28;
  if(row==menu_selection)op1f_paint_box(c,12,y-3,452,25,panel);
  char line[64];menu_item_name(row,line,sizeof line);
  u32 ink=row==menu_selection?red:white;
  label(c,22,y,line,ink,2);
  u32 value=0,has=0;
  if(menu==MENU_VELOCITY && row==1){value=master_velocity;has=1;}
  if(menu==MENU_TRACKS && row){value=track_velocity[row-1u];has=1;}
  if(menu==MENU_CHANNELS && row){value=channel_velocity[channel_ids[row-1u]];has=1;}
  if(menu==MENU_PLAYBACK && row==1){str_copy(line,loop_enabled?"ON":"OFF",sizeof line);label(c,381,y,line,green,2);}
  if(menu==MENU_PLAYLIST && row==6)label(c,381,y,playlist_shuffle?"ON":"OFF",green,2);
  if(menu==MENU_DISPLAY && row==1){label(c,381,y,color_by_track?"ON":"OFF",green,2);}
  if(menu==MENU_DISPLAY && row==2){label(c,381,y,piano_view?"ON":"OFF",green,2);}
  if(menu==MENU_DISPLAY && row==3){label(c,381,y,piano_autozoom?"ON":"OFF",green,2);}
  if(menu==MENU_DISPLAY && row==4){label(c,381,y,roll_zoom==1?"1X":roll_zoom==2?"2X":"4X",green,2);}
  if(menu==MENU_DISPLAY && row==5){
   if(!roll_track_filter)str_copy(line,"ALL",sizeof line);
   else put_number(line,sizeof line,roll_track_filter);
   label(c,381,y,line,green,2);
  }
  if(menu==MENU_PLAYBACK && row==2){value=speed_percent;has=1;}
  if(menu==MENU_PLAYBACK && row==3){
   str_copy(line,transpose<0?"-":"+",sizeof line);
   char number[12];put_number(number,sizeof number,(u32)(transpose<0?-transpose:transpose));
   append(line,sizeof line,number);label(c,383,y,line,grey,2);
  }
  if(has){
   put_number(line,sizeof line,value);append(line,sizeof line,"%");
   label(c,383,y,line,(menu_edit && row==menu_selection)?green:grey,2);
  }
 }
}
static const char* error_name(u32 e){
 if(e==20)return "NO MIDI FILES";
 if(e>=30 && e<40)return e==32?"FILE TOO LARGE":"FILE READ ERROR";
 if(e==41 || e==42)return "BAD MIDI HEADER";
 if(e==43)return "MIDI FORMAT 2";
 if(e==44)return "SMPTE DIVISION";
 if(e==45)return "TOO MANY TRACKS";
 if(e==46)return "TRUNCATED MIDI";
 if(e==47)return "BAD MIDI EVENT";
 if(e==48)return "TOO MANY EVENTS";
 if(e==49)return "MIDI TOO LONG";
 if(e==50)return "NO NOTES";
 if(e==111)return "OUT OF MEMORY";
 if(e>=100)return "FOLDER READ ERROR";
 return "MIDI FILE ERROR";
}
static void label(void*canvas,int x,int y,const char*txt,unsigned color,int scale){
 op1f_paint_text(canvas,x,y,txt,color,scale);
}
// Draw the *real* A0..C8 keyboard (52 white and 36 black keys).
// E-F and B-C must never get a black key between them.
static int piano_is_black(u32 note) {
 u32 m=note%12u;
 return (m==1u||m==3u||m==6u||m==8u||m==10u);
}
static void draw_piano_88(void* c,u32 white,u32 black,u32 orange,u32 cyan,u32 grey,u32 panel) {
 const int left=30,right=450,top=77,white_h=98,black_h=60;
 int low=piano_autozoom?piano_low:21;
 int high=piano_autozoom?piano_high:108;
 // The screen never moves while playing; only explicit mode changes alter it.
 int whites=0;
 for(int note=low;note<=high;++note)if(!piano_is_black((u32)note))++whites;
 if(!whites)return;
 u8 lights[128];for(u32 n=0;n<128;++n)lights[n]=0;
 if(loaded){
  if(mode==PLAYING){
   for(u32 n=0;n<128;++n)lights[n]=active[n]?1u:0u;
  }else{
   for(u32 i=0;i<info.count;++i){
    const MidiEvent* e=&song[i];
    if(e->kind!=MIDI_NOTE_ON || e->due_us>elapsed_us)continue;
    if(roll_end_us[i]<=elapsed_us)continue;
    int pitch=(int)e->note+transpose;
    if(pitch>=0&&pitch<128)lights[pitch]=1;
   }
  }
 }
 op1f_paint_box(c,16,53,448,145,panel);
 int white_index=0;
 for(int note=low;note<=high;++note){
  if(piano_is_black((u32)note))continue;
  int x=left+(int)divide_u32((u32)(white_index*(right-left)),(u32)whites,0);
  int next=left+(int)divide_u32((u32)((white_index+1)*(right-left)),(u32)whites,0);
  op1f_paint_box(c,x,top,next-x-1,white_h,lights[note]?orange:white);
  ++white_index;
 }
 white_index=0;
 for(int note=low;note<=high;++note){
  if(!piano_is_black((u32)note)){++white_index;continue;}
  int mid=left+(int)divide_u32((u32)(white_index*(right-left)),(u32)whites,0);
  int width=(int)divide_u32((u32)(right-left),(u32)whites,0);
  int bwidth=clamped(width*60/100,3,14);
  int x=mid-bwidth/2;
  op1f_paint_box(c,x,top,bwidth,black_h,lights[note]?cyan:black);
 }
 // Octave guide marks stay below the keyboard, never over notes.
 for(int note=low;note<=high;++note){
  if(note%12!=0)continue;
  int idx=0;
  for(int n=low;n<note;++n)if(!piano_is_black((u32)n))++idx;
  int x=left+(int)divide_u32((u32)(idx*(right-left)),(u32)whites,0);
  if(x>right-18)continue;
  char key_name[8]={'C',(char)('0'+note/12-1),0};
  label(c,x,181,key_name,grey,1);
 }
 label(c,16,201,piano_autozoom?"AUTO ZOOM":"FULL 88",orange,1);
 if(mode==PAUSED)label(c,174,201,"JOG: AUDIBLE STEP",grey,1);
 else label(c,174,201,"JOG: FF / RWD",grey,1);
}

extern "C" void midiplayer_frame(const Op1fFrame* now) OP1F_NAMED("midiplayer_frame");
extern "C" void midiplayer_frame(const Op1fFrame* now){
 if(now->bytes<FRAME_BYTES)return;
 if(!ready){if(op1f_page_stand_in(&op1f_card_midiplayer,ASK,0))ready=1;}
 const u32 page=(now->page==&op1f_card_midiplayer)?1u:0u;
 if(!started){started=1;pending_refresh=1;}
 // COM/disk-mode transition is distinct from changing to SYNTH/TAPE pages.
 // Request STOP only on entry into COM, never on a generic page exit.
 if(!old_disk && now->disk && (mode==PLAYING || mode==PAUSED || mode==PLAYLIST_GAP))
  ++stop_request;
 if(old_disk && !now->disk)pending_refresh=1;
 old_disk=now->disk?1u:0u;
 if(page && !old_page)pending_refresh=1;
 old_page=page;
 // The tick has ended every voice and stopped itself before we replace song[].
 if(load_barrier==2){
  index=pending_jump_file;playlist_step=pending_jump_step;
  playlist_pos=playlist_order[playlist_step];playlist_active=1;
  playlist_gap_left_us=0;playlist_advance=0;
  load_song();
  load_barrier=0;
  if(loaded && pending_jump_was_playing){mode=PLAYING;cursor=0;elapsed_us=0;}
 }
 // A finished song requests its successor; loading files is DISPLAY thread only.
 // Do not call op1f_read from the real-time sequencer tick.
 if(page && !now->disk && playlist_advance){
  playlist_advance=0;
  if(playlist_active && playlist_count){
   u32 next_step=playlist_step+1u;
   if(next_step>=playlist_count){
    if(loop_enabled){playlist_make_order();next_step=0;}
    else{playlist_active=0;next_step=playlist_count;}
   }
   u32 file_index=0;
   if(next_step<playlist_count && playlist_lookup(playlist_order[next_step],&file_index)){
    playlist_step=next_step;playlist_pos=playlist_order[next_step];index=file_index;
    // Hard separation: silence old song, recalculate BOTH views on load,
    // then start the next song only after its fixed 2-second gap.
    mode=STOPPED;playlist_gap_left_us=0;
    load_song();
    if(loaded){mode=PLAYING;cursor=0;elapsed_us=0;}
   }else playlist_active=0;
  }
 }
 // SHIFT + yellow jog gives previous/next playlist song (instead of seek).
 int jump=song_turn_total-seen_song_turn;
 seen_song_turn=song_turn_total;
 if(jump && page && !now->disk && playlist_count){
  if(!playlist_active)playlist_make_order();
  int next=clamped((int)playlist_step+jump,0,(int)playlist_count-1);
  u32 file_index=0;
  if(playlist_lookup(playlist_order[(u32)next],&file_index)){
   u32 was_playing=(mode==PLAYING || mode==PLAYLIST_GAP);
   pending_jump_file=file_index;pending_jump_step=(u32)next;
   pending_jump_was_playing=was_playing;load_barrier=1;
  }
 }
 if(page && !now->disk)playlist_save();
 if(pending_refresh && !now->disk && mode!=PLAYING && mode!=PAUSED && mode!=PLAYLIST_GAP){
  pending_refresh=0;scan();load_song();
 }
 int change=turn_total-seen_turn;seen_turn=turn_total;
 int tr=transpose_total-seen_transpose;seen_transpose=transpose_total;
 int sp=speed_total-seen_speed;seen_speed=speed_total;
 if(sp)speed_percent=(u32)clamped((int)speed_percent+sp*5,50,200);
 if(tr)transpose=clamped(transpose+tr,-24,24);
 if(change && page && !now->disk && mode!=PLAYING && mode!=PAUSED && file_count){
  int next=clamped((int)index+change,0,(int)file_count-1);
  if(index!=(u32)next){index=(u32)next;load_song();}
 }


 if(page && !now->disk){
  process_menu();
  if(view_clicks!=seen_view_clicks){seen_view_clicks=view_clicks;
   if(menu==MENU_CLOSED)piano_view=!piano_view;
  }
  if(zoom_clicks!=seen_zoom_clicks){seen_zoom_clicks=zoom_clicks;
   if(menu==MENU_CLOSED)piano_autozoom=!piano_autozoom;
  }
 }
 if(!page || !now->canvas)return;
 void* c=now->canvas;
 const u32 BG=OP1F_COLOUR(20,27,35);
 const u32 PANEL=OP1F_COLOUR(29,39,50);
 const u32 GRID=OP1F_COLOUR(48,59,70);
 const u32 WHITE=OP1F_COLOUR(230,235,238);
 const u32 GREY=OP1F_COLOUR(145,157,169);
 const u32 BLUE=OP1F_COLOUR(105,174,235);
 const u32 ORANGE=OP1F_COLOUR(230,168,93);
 const u32 GREEN=OP1F_COLOUR(115,215,169);
 const u32 YELLOW=OP1F_COLOUR(241,205,106);
 const u32 RED=OP1F_COLOUR(232,126,136);
 op1f_paint_box(c,0,0,480,240,BG);
 if(menu!=MENU_CLOSED){draw_menu(c,BG,PANEL,WHITE,GREY,RED,GREEN);return;}

 if(help_held){
  label(c,16,12,"MIDI PLAYER - HELP",WHITE,2);
  op1f_paint_box(c,16,39,448,1,PANEL);
  label(c,16,52,"BLUE",BLUE,2);
  label(c,16,75,"TURN: SELECT MIDI FILE",WHITE,1);
  label(c,16,91,"PRESS: PLAY / PAUSE",WHITE,1);
  label(c,248,52,"YELLOW JOG",ORANGE,2);
  label(c,248,75,"TURN: SEEK / STEP",WHITE,1);
  label(c,248,91,"PRESS: PIANO VIEW",WHITE,1);
  label(c,248,106,"SHIFT+PRESS: AUTO ZOOM",WHITE,1);
  label(c,16,119,"GRAY",WHITE,2);
  label(c,16,142,"PRESS: LOOP / ONCE",WHITE,1);
  label(c,16,158,"TURN: SPEED",WHITE,1);
  label(c,16,174,"SHIFT+BLUE: STOP",WHITE,1);
  label(c,248,119,"RED",RED,2);
  label(c,248,142,"PRESS: SETTINGS MENU",WHITE,1);
  label(c,248,158,"TURN: PITCH / MENU SELECT",WHITE,1);
  op1f_paint_box(c,16,192,448,1,PANEL);
  label(c,16,205,"RELEASE HELP TO RETURN",GREY,1);
  label(c,16,221,"PLAYBACK CONTINUES",GREEN,1);
  return;
 }

 // Fixed-size, fixed-width title window: 22 chars at scale 2.
 // Long filenames scroll in a seamless circular marquee.
 const char* title=file_count?current:"NO MIDI FILES";
 u32 name_len=0;
 while(title[name_len] && name_len<NAME_BYTES)++name_len;
 char title_line[24];
 const u32 visible=22;
 u32 offset=0;
 if(name_len>visible){
  // Four spaces provide the gap between repeated filename copies.
  u32 frame_step=title_frames; offset=divide_u32(frame_step,name_len+4u,&offset);
  if(title_frames>=0xfffffff0u)title_frames=0;
  ++title_frames;
 }
 for(u32 i=0;i<visible;++i){
  u32 at=offset+i;
  if(name_len>visible){
   u32 rem=0; divide_u32(at,name_len+4u,&rem); at=rem;
   title_line[i]=(at<name_len)?title[at]:' ';
  }else title_line[i]=(i<name_len)?title[i]:' ';
 }
 title_line[visible]=0;
 label(c,16,8,title_line,file_count?WHITE:ORANGE,2);

 // One transport status icon only.
 if(mode==PLAYING){
  for(int k=0;k<11;++k)
   op1f_paint_box(c,341+k,12+k/2,1,13-k,GREEN);
 }else if(mode==PAUSED){
  op1f_paint_box(c,341,14,4,13,YELLOW);
  op1f_paint_box(c,349,14,4,13,YELLOW);
 }else{
  op1f_paint_box(c,341,14,13,13,RED);
 }

 // Song position in MM:SS / MM:SS. Retains the fixed title window.
 u32 sec=divide_u32(elapsed_us,1000000u,0);
 u32 total=loaded?divide_u32(info.duration_us,1000000u,0):0;
 char time_text[20];
 u32 m=divide_u32(sec,60u,0),ss=sec%60u;
 u32 tm=divide_u32(total,60u,0),ts=total%60u;
 // Clamp very long pieces to 99:59 in the narrow heading area.
 if(m>99u){m=99u;ss=59u;}
 if(tm>99u){tm=99u;ts=59u;}
 time_text[0]=(char)('0'+m/10);time_text[1]=(char)('0'+m%10);
 time_text[2]=':';time_text[3]=(char)('0'+ss/10);time_text[4]=(char)('0'+ss%10);
 time_text[5]=' ';time_text[6]='/';time_text[7]=' ';
 time_text[8]=(char)('0'+tm/10);time_text[9]=(char)('0'+tm%10);
 time_text[10]=':';time_text[11]=(char)('0'+ts/10);time_text[12]=(char)('0'+ts%10);
 time_text[13]=0;
 label(c,362,17,time_text,WHITE,1);

 // Small file number and actual track/note statistics.
 put_number(text,sizeof text,index+1);
 label(c,16,36,text,ORANGE,1);
 label(c,34,36,"/",GREY,1);
 put_number(text,sizeof text,file_count);
 label(c,44,36,text,WHITE,1);
 label(c,86,36,"TRACKS",GREY,1);
 put_number(text,sizeof text,loaded?info.tracks:0);
 label(c,131,36,text,WHITE,1);
 label(c,185,36,"NOTES",GREY,1);
 put_number(text,sizeof text,loaded?info.notes:0);
 label(c,224,36,text,WHITE,1);

 if(piano_view){
  draw_piano_88(c,WHITE,BG,ORANGE,RED,GREY,PANEL);
 }else{
 // Real piano roll: 36 semitone rows, x=49..463, y=53..196.
 // Horizontal scale: 4 pixels per 100ms, playhead at x=173.
 const int kLeft=49,kTop=53,kBottom=197,kRight=464;
 const int kRows=36,kRowH=4,kHeadX=173;
 op1f_paint_box(c,16,kTop,448,kBottom-kTop,PANEL);
 const u32 unit_us=100000u/roll_zoom;
 u32 now_unit=divide_u32(elapsed_us,unit_us,0);

 // The entire MIDI song was scanned once in load_song(). No vertical
 // viewport movement during PLAY, PAUSE, seeking, or audible stepping.
 const int fixedRows=(int)roll_rows;
 const int rowHeight=clamped((kBottom-kTop)/fixedRows,1,4);
 // Keyboard: alternating natural/accidental notes, aligned to grid.
 for(int row=0;row<fixedRows;++row){
  int pitch=(int)roll_low+fixedRows-1-row;
  int y=kTop+(row*(kBottom-kTop))/fixedRows;
  int nextY=kTop+((row+1)*(kBottom-kTop))/fixedRows;
  int drawH=clamped(nextY-y,1,4);
  u32 rem=0; divide_u32((u32)pitch,12u,&rem); int semitone=(int)rem;
  int black=(semitone==1||semitone==3||semitone==6||
             semitone==8||semitone==10);
  op1f_paint_box(c,16,y,32,drawH,black?BG:WHITE);
  if(black)op1f_paint_box(c,16,y,19,drawH,GRID);
  if(semitone==0)op1f_paint_box(c,38,y,7,drawH,ORANGE); // C octave marker
  op1f_paint_box(c,kLeft,y,kRight-kLeft,1,GRID);
 }
 op1f_paint_box(c,48,kTop,1,kBottom-kTop,GREY);
 for(int x=kHeadX-120;x<kRight;x+=40)
  if(x>=kLeft)op1f_paint_box(c,x,kTop,1,kBottom-kTop,GRID);

 if(loaded && info.count){
  // Time-window scan, bounded to keep GUI frame work predictable.
  // No changes to sequencer tick or MIDI dispatch.
  u32 first=cursor>1024u?cursor-1024u:0u;
  u32 end=cursor+1024u;
  if(end>info.count)end=info.count;
  for(u32 i=first;i<end;++i){
   const MidiEvent* e=&song[i];
   if(e->kind!=MIDI_NOTE_ON || (roll_track_filter && e->track!=roll_track_filter-1u))continue;
   u32 from=divide_u32(e->due_us,unit_us,0);
   u32 until=divide_u32(roll_end_us[i],unit_us,0);
   if(until<from+1u)until=from+1u;
   if(until+32u<now_unit || from>now_unit+73u)continue;
   int pitch=(int)e->note+transpose;
   if(pitch<(int)roll_low||pitch>=(int)roll_low+fixedRows)continue;
   int x=kHeadX+((int)from-(int)now_unit)*4;
   int right=kHeadX+((int)until-(int)now_unit)*4;
   if(x<kLeft)x=kLeft;
   if(right>kRight)right=kRight;
   if(right<=x)continue;
   int row=fixedRows-1-(pitch-(int)roll_low);
   int y=kTop+(row*(kBottom-kTop))/fixedRows;
   int nextY=kTop+((row+1)*(kBottom-kTop))/fixedRows;
   op1f_paint_box(c,x,y,right-x,clamped(nextY-y,1,4),
                  color_by_track?
                   ((e->track%4u)==0?ORANGE:(e->track%4u)==1?BLUE:
                    (e->track%4u)==2?GREEN:YELLOW):
                   ((e->channel&1u)?BLUE:ORANGE));
  }
 }
 // Playhead is always visible above the note bars.
 op1f_paint_box(c,kHeadX,kTop,2,kBottom-kTop,GREEN);
 if(error){
  op1f_paint_box(c,49,95,410,44,BG);
  label(c,59,107,error_name(error),ORANGE,2);
 }

 } // end selected piano-roll view
 // Compact colored labels only; same font size throughout.
 label(c,16,212,"PLAY/PAUSE",BLUE,1);
 label(c,130,212,loop_enabled?"LOOP":"ONCE",ORANGE,1);
 label(c,236,212,"SPEED",WHITE,1);
 put_number(text,sizeof text,speed_percent);
 label(c,275,212,text,WHITE,1);
 label(c,303,212,"%",WHITE,1);
 label(c,349,212,"PITCH",RED,1);
 label(c,390,212,transpose>=0?"+":"-",RED,1);
 put_number(text,sizeof text,(u32)(transpose>=0?transpose:-transpose));
 label(c,399,212,text,RED,1);
 if(!seq_enabled)label(c,16,229,"SEQ OFF",ORANGE,1);
}

// Blackfin freestanding runtime, resolving the four compiler helpers.
// This restores all signed/unsigned division and modulo with no libc dependency.
static unsigned midi_divmod32(unsigned n, unsigned d, unsigned* rem) {
 if(!d){if(rem)*rem=0;return 0;}
 unsigned q=0,r=0;
 for(int i=31;i>=0;--i){
  unsigned carry=r>>31;
  r=(r<<1)|((n>>i)&1u);
  if(carry || r>=d){r-=d;q|=(1u<<i);}
 }
 if(rem)*rem=r;
 return q;
}
extern "C" unsigned __udivsi3(unsigned a,unsigned b){return midi_divmod32(a,b,0);}
extern "C" unsigned __umodsi3(unsigned a,unsigned b){
 unsigned r=0;midi_divmod32(a,b,&r);return r;
}
extern "C" int __divsi3(int a,int b){
 if(!b)return 0;
 unsigned ua=a<0?0u-(unsigned)a:(unsigned)a;
 unsigned ub=b<0?0u-(unsigned)b:(unsigned)b;
 unsigned q=midi_divmod32(ua,ub,0);
 if((a<0)!=(b<0))q=0u-q;
 return (int)q;
}
extern "C" int __modsi3(int a,int b){
 if(!b)return 0;
 unsigned ua=a<0?0u-(unsigned)a:(unsigned)a;
 unsigned ub=b<0?0u-(unsigned)b:(unsigned)b;
 unsigned r=0;midi_divmod32(ua,ub,&r);
 if(a<0)r=0u-r;
 return (int)r;
}
