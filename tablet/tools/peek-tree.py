import struct,sys,re
buf=open(sys.argv[1],'rb').read()
# show territory/language of a few file nodes in the first big tree found via manifest
import csv
rows=[l.split('\t') for l in open(sys.argv[2]).read().splitlines()[1:]]
root=int(rows[0][0],16)
for i in range(1,40):
    o=root+i*22; noff,fl=struct.unpack_from('>IH',buf,o)
    if not fl&2:
        t,l,d=struct.unpack_from('>HHI',buf,o+6); ts=struct.unpack_from('>Q',buf,o+14)[0]; print('file flags',fl,'territory',t,'lang',l,'mtime',ts)
