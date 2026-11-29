# Call `make DIFF=meld`, for example, to get a fancy diff
# If the build fails on a Mac, change --ignore-trailing-space to --ignore-space-change
DIFF = diff --ignore-trailing-space --ignore-blank-lines
BASEPATH = ../../..
DIALOGC = $(BASEPATH)/src/dialogc

all: test clean

embed.zblorb: $(DIALOGC) embed.dg cover.png starrynight.jpg boing.mp3 Makefile
	$(DIALOGC) embed.dg -t zblorb --cover cover.png --cover-alt "Cover Art"

helloworld.zblorb: $(DIALOGC) helloworld.dg cover.png starrynight.jpg boing.mp3 Makefile
	$(DIALOGC) helloworld.dg -t zblorb --cover cover.png --cover-alt "Cover Art"

list.out: blorbtool.py helloworld.zblorb
	./blorbtool.py -v helloworld.zblorb list > list.out
	perl -i -pe 's/\d\d+/---/g' list.out

index.out: blorbtool.py helloworld.zblorb
	./blorbtool.py -v helloworld.zblorb index > index.out
	perl -i -pe 's/\d\d+/---/g' index.out

play.out: helloworld.zblorb
	dfrotz -w 80 -s 1234 -h 999 -m -q helloworld.zblorb > play.out

%.test: %.out %.gold
	$(DIFF) $*.out $*.gold

test: list.test index.test play.test

clean:
	rm -f helloworld.zblorb *.out

.PHONY: all test clean
