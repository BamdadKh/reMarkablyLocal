//! Just enough HTTP/1.1 to change the Host header of every request on a kept-alive connection:
//! the request head is rewritten, and the body is passed on according to its framing.

use std::io::{Error, ErrorKind, Result};
use tokio::io::{AsyncBufRead, AsyncBufReadExt, AsyncReadExt, AsyncWrite, AsyncWriteExt};

const HEAD_LIMIT: usize = 64 * 1024;

#[derive(Debug, PartialEq)]
enum Body {
    Length(u64),
    Chunked,
    /// The connection changes protocol: everything after the head is passed on as it comes.
    Upgrade,
}

fn bad(message: &str) -> Error {
    Error::new(ErrorKind::InvalidData, message.to_string())
}

/// One line including its newline, or None at the end of the stream.
async fn line<R: AsyncBufRead + Unpin>(from: &mut R) -> Result<Option<Vec<u8>>> {
    let mut line = Vec::new();
    let read = (&mut *from).take(HEAD_LIMIT as u64).read_until(b'\n', &mut line).await?;
    if read == 0 {
        return Ok(None);
    }
    if line.last() != Some(&b'\n') {
        return Err(bad("line too long or cut off"));
    }
    Ok(Some(line))
}

fn rewrite(head: &[Vec<u8>], authority: &str) -> Result<(Vec<u8>, Body)> {
    let mut out = head[0].clone();
    out.extend_from_slice(format!("Host: {authority}\r\n").as_bytes());
    let (mut length, mut chunked, mut upgrade) = (None, false, false);
    for header in &head[1..] {
        let colon = header.iter().position(|&b| b == b':').ok_or_else(|| bad("header without a colon"))?;
        let name = String::from_utf8_lossy(&header[..colon]).to_ascii_lowercase();
        let value = String::from_utf8_lossy(&header[colon + 1..]).trim().to_ascii_lowercase();
        // spaces around the name would let the two ends read the request differently
        if name.trim() != name || name.is_empty() {
            return Err(bad("malformed header"));
        }
        match name.as_str() {
            "host" => continue,
            "content-length" => {
                let n: u64 = value.parse().map_err(|_| bad("bad content-length"))?;
                if length.replace(n).is_some_and(|old| old != n) {
                    return Err(bad("two different content-lengths"));
                }
            }
            "transfer-encoding" => {
                if value != "chunked" {
                    return Err(bad("unsupported transfer-encoding"));
                }
                chunked = true;
            }
            "upgrade" => upgrade = true,
            _ => {}
        }
        out.extend_from_slice(header);
    }
    out.extend_from_slice(b"\r\n");
    let body = match (upgrade, chunked, length) {
        (_, true, Some(_)) => return Err(bad("both content-length and chunked")),
        (true, false, None | Some(0)) => Body::Upgrade,
        (true, _, _) => return Err(bad("upgrade with a body")),
        (false, true, None) => Body::Chunked,
        (false, false, n) => Body::Length(n.unwrap_or(0)),
    };
    Ok((out, body))
}

async fn copy_exactly<R: AsyncBufRead + Unpin, W: AsyncWrite + Unpin>(from: &mut R, to: &mut W, n: u64) -> Result<()> {
    let copied = tokio::io::copy_buf(&mut (&mut *from).take(n), to).await?;
    if copied != n {
        return Err(bad("body cut off"));
    }
    Ok(())
}

async fn copy_chunked<R: AsyncBufRead + Unpin, W: AsyncWrite + Unpin>(from: &mut R, to: &mut W) -> Result<()> {
    loop {
        let size_line = line(from).await?.ok_or_else(|| bad("body cut off"))?;
        let text = String::from_utf8_lossy(&size_line);
        let digits = text.split(';').next().unwrap_or("").trim();
        let size = u64::from_str_radix(digits, 16).map_err(|_| bad("bad chunk size"))?;
        to.write_all(&size_line).await?;
        if size == 0 {
            loop {
                let trailer = line(from).await?.ok_or_else(|| bad("body cut off"))?;
                to.write_all(&trailer).await?;
                if trailer == b"\r\n" {
                    return Ok(());
                }
            }
        }
        copy_exactly(from, to, size.checked_add(2).ok_or_else(|| bad("bad chunk size"))?).await?;
        to.flush().await?;
    }
}

/// Passes requests from the client to the server until the client stops sending.
pub async fn forward_requests<R, W>(from: &mut R, to: &mut W, authority: &str) -> Result<()>
where
    R: AsyncBufRead + Unpin,
    W: AsyncWrite + Unpin,
{
    loop {
        let mut head: Vec<Vec<u8>> = Vec::new();
        let mut size = 0;
        loop {
            let Some(next) = line(from).await? else {
                return if head.is_empty() { Ok(()) } else { Err(bad("request cut off")) };
            };
            size += next.len();
            if size > HEAD_LIMIT {
                return Err(bad("request head too large"));
            }
            if next == b"\r\n" {
                if head.is_empty() {
                    continue; // blank lines between requests are allowed
                }
                break;
            }
            if !next.ends_with(b"\r\n") {
                return Err(bad("bare newline in request head"));
            }
            head.push(next);
        }
        let (rewritten, body) = rewrite(&head, authority)?;
        to.write_all(&rewritten).await?;
        to.flush().await?;
        match body {
            Body::Length(n) => copy_exactly(from, to, n).await?,
            Body::Chunked => copy_chunked(from, to).await?,
            Body::Upgrade => {
                // flushed as it arrives: these are small messages that must not wait
                loop {
                    let n = {
                        let data = from.fill_buf().await?;
                        if data.is_empty() {
                            return Ok(());
                        }
                        to.write_all(data).await?;
                        data.len()
                    };
                    from.consume(n);
                    to.flush().await?;
                }
            }
        }
        to.flush().await?;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    async fn forward(input: &str) -> Result<String> {
        let mut out = Vec::new();
        forward_requests(&mut input.as_bytes(), &mut out, "my.example").await?;
        Ok(String::from_utf8(out).unwrap())
    }

    #[tokio::test]
    async fn every_request_on_a_connection_gets_the_new_host() {
        let input = "PUT /a HTTP/1.1\r\nHost: old\r\nContent-Length: 5\r\n\r\nhello\
                     POST /b HTTP/1.1\r\nhOsT: old\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n\
                     GET /c HTTP/1.1\r\nHost: old\r\n\r\n";
        let expected = "PUT /a HTTP/1.1\r\nHost: my.example\r\nContent-Length: 5\r\n\r\nhello\
                        POST /b HTTP/1.1\r\nHost: my.example\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n\
                        GET /c HTTP/1.1\r\nHost: my.example\r\n\r\n";
        assert_eq!(forward(input).await.unwrap(), expected);
    }

    #[tokio::test]
    async fn a_body_is_not_mistaken_for_a_request() {
        let body = "GET / HTTP/1.1\r\nHost: old\r\n\r\n";
        let input = format!("PUT /a HTTP/1.1\r\nContent-Length: {}\r\n\r\n{body}", body.len());
        assert!(forward(&input).await.unwrap().ends_with(body));
    }

    #[tokio::test]
    async fn after_an_upgrade_bytes_pass_unchanged() {
        let input = "GET /ws HTTP/1.1\r\nHost: old\r\nUpgrade: websocket\r\n\r\n\x01\x02Host: old\r\n\r\n";
        assert!(forward(input).await.unwrap().ends_with("\x01\x02Host: old\r\n\r\n"));
    }

    #[tokio::test]
    async fn ambiguous_requests_are_refused() {
        for input in [
            "PUT / HTTP/1.1\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n",
            "PUT / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n",
            "PUT / HTTP/1.1\r\nContent-Length : 1\r\n\r\nx",
            "PUT / HTTP/1.1\nHost: x\n\n",
            "PUT / HTTP/1.1\r\nContent-Length: 9\r\n\r\nshort",
        ] {
            assert!(forward(input).await.is_err(), "{input:?}");
        }
    }
}
