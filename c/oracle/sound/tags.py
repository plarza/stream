"""Files with every kind of tag, and those that aren't as they should be: tags.py <bare.mp3> <heard> <out>."""
import sys
import shutil,struct,base64,zlib,os
from mutagen.id3 import TIT2,TPE1,TPE2,TALB,TRCK,TPOS,TDRC,TXXX,USLT,APIC
from mutagen.id3 import ID3
from mutagen.flac import FLAC,Picture
from mutagen.mp4 import MP4,MP4FreeForm,MP4Cover
from mutagen.oggvorbis import OggVorbis
from mutagen.oggopus import OggOpus
from mutagen.apev2 import APEv2,APEValue
from mutagen.wave import WAVE
from mutagen.aiff import AIFF
bare,G,out=[os.path.abspath(a) for a in sys.argv[1:]]
G+='/'
os.chdir(out)
def cp(s,d): shutil.copy(G+s if not s.startswith('/') else s,d); return d
jpg=b'\xff\xd8\xff\xe0'+bytes(range(256))*3; png=b'\x89PNG\r\n\x1a\n'+bytes(range(255,-1,-1))*2
def full(enc):
    t=ID3(); t.add(TIT2(enc,['Søng “Ü”' if enc else 'Söng'])); t.add(TPE1(enc,['Björk feat. X'])); t.add(TPE2(enc,['Björk'])); t.add(TALB(enc,['Álbum'])); t.add(TRCK(enc,['3/12'])); t.add(TPOS(enc,['2/2'])); t.add(TDRC(enc,['2019-05-17']))
    t.add(TXXX(enc,'REPLAYGAIN_TRACK_GAIN',['-6.52 dB'])); t.add(TXXX(enc,'replaygain_track_peak',['0.988553'])); t.add(USLT(enc,'eng','d','La la\nlö')); t.add(APIC(enc,'image/png',4,'back',png)); t.add(APIC(enc,'image/jpeg',3,'front',jpg)); return t
for enc in (0,1,2,3):
    for v in (3,4):
        if v==3 and enc>1: continue
        full(enc).save(cp(bare,f'id3v2{v}_e{enc}.mp3'),v2_version=v,v1=0)
t=full(3); t.add(TPE1(3,['One','Two'])); t.add(TIT2(3,['','B'])); t.save(cp(bare,'multi.mp3'),v1=0)
t=full(1); t.save(cp(bare,'both.mp3'),v1=2)
def id3(ver,flags,frames): 
    n=len(frames); return b'ID3'+bytes([ver,0,flags])+bytes([(n>>21)&127,(n>>14)&127,(n>>7)&127,n&127])+frames
mp3=open(bare,'rb').read()
def w(n,b): open(n,'wb').write(b)
def f22(i,b): return i+struct.pack('>I',len(b))[1:]+b
w('v22.mp3',id3(2,0,f22(b'TT2',b'\0Old title\0')+f22(b'TP1',b'\1\xff\xfeA\0r\0t\0')+f22(b'TP2',b'\0AA')+f22(b'TAL',b'\0Alb')+f22(b'TRK',b'\0'+b'7/9')+f22(b'TPA',b'\0'+b'1')+f22(b'TYE',b'\0'+b'1999')+f22(b'PIC',b'\0JPG\3desc\0'+jpg)+f22(b'TXX',b'\0replaygain_track_gain\0-3.1 dB')+bytes(100))+mp3)
def f3(i,b,fl=0): return i+struct.pack('>IH',len(b),fl)+b
def ss(n): return bytes([(n>>21)&127,(n>>14)&127,(n>>7)&127,n&127])
def f4(i,b,fl=0): return i+ss(len(b))+struct.pack('>H',fl)+b
def uns(b): 
    o=bytearray()
    for i,c in enumerate(b):
        o.append(c)
        if c==255 and (i+1==len(b) or b[i+1]>=0xe0 or b[i+1]==0): o.append(0)
    return bytes(o)
body=f3(b'TIT2',b'\1\xff\xfeU\0n\0s\0')+f3(b'APIC',b'\0image/jpeg\0\3\0'+jpg+b'\xff\xff\0\xff')+f3(b'TPE1',b'\0Who')
w('v23_unsync.mp3',id3(3,0x80,uns(body))+mp3)
w('v24_unsync.mp3',id3(4,0x80,f4(b'TIT2',uns(b'\1\xff\xfeU\0n\0'),2)+f4(b'APIC',uns(b'\0image/jpeg\0\3\0'+jpg),2)+f4(b'TPE1',b'\3Who'))+mp3)
z=b'\0'+b'Zipped title'*4
w('v23_zip.mp3',id3(3,0,f3(b'TIT2',struct.pack('>I',len(z))+zlib.compress(z),0x80)+f3(b'TPE1',b'\0Z'))+mp3)
w('v24_zip.mp3',id3(4,0,f4(b'TIT2',ss(len(z))+zlib.compress(z),9)+f4(b'TPE1',b'\0'+b'G'+b'rp',0))+mp3)
w('v24_len.mp3',id3(4,0,f4(b'TIT2',ss(6)+b'\3Title',1)+f4(b'TPE1',b'\x07\0Group',0x40))+mp3)
w('dupes.mp3',id3(4,0,f4(b'TIT2',b'\3First')+f4(b'TIT2',b'\3Second')+f4(b'TIT2',b'\3')+f4(b'TRCK',b'\3'+b'4/')+f4(b'TPOS',b'\3 2 / 3 ')+f4(b'TDRC',b'\3'+b'2004'))+mp3)
w('dates.mp3',id3(3,0,f3(b'TYER',b'\0'+b'2001')+f3(b'TDAT',b'\0'+b'2512')+f3(b'TIME',b'\0'+b'1030')+f3(b'TIT2',b'\0D'))+mp3)
w('ext.mp3',id3(3,0x40,struct.pack('>IHI',6,0,0)+f3(b'TIT2',b'\0Extended'))+mp3)
w('junk.mp3',b'JUNKJUNKJUNK'+id3(3,0,f3(b'TIT2',b'\0Behind junk'))+mp3)
w('two.mp3',id3(3,0,f3(b'TIT2',b'\0One'))+id3(3,0,f3(b'TPE1',b'\0Two'))+mp3)
w('v2ids.mp3',id3(3,0,b'TT2\0'+struct.pack('>IH',6,0)+b'\0Three')+mp3)
v1=b'TAG'+b'V1 title'.ljust(30,b'\0')+b'V1 artist'.ljust(30,b' ')+b'V1 album that is as long as it'+b'1987'+b'comment'.ljust(28,b'\0')+b'\0\x05\x11'
w('v1.mp3',mp3+v1); w('none.mp3',mp3)
a=APEv2(); a['Title']='Ape title'; a['Artist']=['A1','A2']; a['Album Artist']='AA'; a['Album']='Apes'; a['Track']='5/6'; a['Disc']='1'; a['Year']='2011-01-02'; a['REPLAYGAIN_TRACK_GAIN']='+1.25 dB'; a['REPLAYGAIN_TRACK_PEAK']='0.5'; a.save(cp(bare,'ape.mp3'))
w('ape_v1.mp3',open('ape.mp3','rb').read()+v1)
t=full(3); t.save(cp(os.path.abspath('ape.mp3'),'ape_id3.mp3'),v1=0)
for s,d in (('vbr.mp3','vbr.mp3'),('low.mp3','low.mp3')): cp(s,d)
f=FLAC(cp('16.flac','vc.flac')); f['TITLE']='Flåc'; f['artist']=['First','Second']; f['ALBUM ARTIST']='AA'; f['album']='Al'; f['tracknumber']='03/11'; f['discnumber']='1'; f['date']='2020'; f['replaygain_track_gain']='-7.10 dB'; f['replaygain_track_peak']='1.0'
for ty,d in ((2,png),(3,jpg)):
    p=Picture(); p.type=ty; p.mime='image/x'; p.desc='dé'; p.data=d; f.add_picture(p)
f.save()
f=FLAC(cp('mono.flac','vc2.flac')); f['tracknumber']='A1'; f['date']='17 May 2019'; f['year']='2018'; f['title']='  spaced  '; f.save()
cp('24.flac','24.flac')
w('id3.flac',id3(3,0,f3(b'TIT2',b'\0Wrong place'))+open('vc.flac','rb').read())
def pic(ty,d): p=Picture(); p.type=ty; p.mime='image/jpeg'; p.data=d; return base64.b64encode(p.write()).decode()
for K,s,d in ((OggVorbis,'mono.ogg','v.ogg'),(OggOpus,'music.opus','o.opus')):
    o=K(cp(s,d)); o.delete(); o['title']='Ogg'; o['artist']='Ar'; o['albumartist']='AA'; o['album']='Al'; o['tracknumber']='9'; o['date']='1970-1-2'; o['REPLAYGAIN_TRACK_GAIN']='-1 db'; o['metadata_block_picture']=[pic(0,png),pic(3,jpg*(100 if d=='v.ogg' else 1))]; o['lyrics']='[00:01.00]hi'; o['R128_TRACK_GAIN']='-256'; o.save()
for n in ('q2.ogg','coarse.ogg','long.opus','flac.oga'): cp(n,n)
for s,d in (('lc.m4a','a.m4a'),('alac.m4a','l.m4a')):
    m=MP4(cp(s,d)); m['\xa9nam']='Emp four'; m['\xa9ART']=['A','B']; m['aART']='AA'; m['\xa9alb']='Al'; m['trkn']=[(4,10)]; m['disk']=[(1,0)]; m['\xa9day']='2015-09-01T07:00:00Z'; m['\xa9lyr']='words'
    m['----:com.apple.iTunes:replaygain_track_gain']=MP4FreeForm(b'-5.5 dB'); m['----:com.apple.iTunes:REPLAYGAIN_TRACK_PEAK']=MP4FreeForm(b'0.9'); m['covr']=[MP4Cover(png,MP4Cover.FORMAT_PNG),MP4Cover(jpg,MP4Cover.FORMAT_JPEG)]; m.save()
for n in ('alac24.m4a','fragments.mp4'): cp(n,n)
x=WAVE(cp('s16le.wav','id3.wav')); x.add_tags(); x.tags.add(TIT2(3,['Wave'])); x.tags.add(TRCK(3,['2'])); x.save()
x=AIFF(cp('s16be.aiff','id3.aiff')); x.add_tags(); x.tags.add(TIT2(3,['Aiff'])); x.tags.add(APIC(3,'image/png',0,'',png)); x.save()
def riff(b,ch): b=b+ch; return b[:4]+struct.pack('<I',len(b)-8)+b[8:]
def lst(*it): 
    b=b'INFO'
    for k,v in it: b+=k+struct.pack('<I',len(v))+v+(b'\0' if len(v)&1 else b'')
    return b'LIST'+struct.pack('<I',len(b))+b
wv=open(G+'s16le.wav','rb').read()
w('info.wav',riff(wv,lst((b'INAM',b'Info title\0'),(b'IART',b'Ann\0'),(b'IPRD',b'Prod'),(b'ITRK',b'8\0'),(b'ICRD',b'2003-04-05\0'))))
for n in ('u8','s24le','f32le','alaw'): cp(n+'.wav',n+'.wav')
def form(b,ch): b=b+ch; return b[:4]+struct.pack('>I',len(b)-8)+b[8:]
w('text.aiff',form(open(G+'s16be.aiff','rb').read(),b'NAME'+struct.pack('>I',5)+b'Named\0'+b'AUTH'+struct.pack('>I',4)+b'Auth'))
cp('s24be.aiff','s24be.aiff')
cp('raw.aac','raw.aac')
w('id3.aac',id3(4,0,f4(b'TIT2',b'\3Raw aac'))+open(G+'raw.aac','rb').read()+v1)
