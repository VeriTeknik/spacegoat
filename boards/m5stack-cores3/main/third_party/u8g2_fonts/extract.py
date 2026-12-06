import re,sys
src=open('u8g2_fonts.c',encoding='latin-1').read()
out=[]
for n in sys.argv[1:]:
    m=re.search(r'/\*\s*\n\s*Fontname:[^\n]*\n(?:[^\n]*\n){1,8}?\*/\s*\nconst uint8_t '+n+r'\[(\d+)\] U8G2_FONT_SECTION\("'+n+r'"\) =\s*\n(.*?);\n',src,re.S)
    assert m,n
    hdr=src[m.start():src.index('const uint8_t',m.start())]
    out.append((n,m.group(1),hdr,m.group(2)))
for n,sz,hdr,body in out:
    sys.stdout.write(hdr+'const uint8_t sg_'+n[5:]+'['+sz+'] =\n'+body+';\n\n')
