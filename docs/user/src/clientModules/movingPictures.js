// A Pause / Play button under every moving picture (WCAG 2.2.2).
//
// A moving picture is <picture><source srcset="still.png"
// media="(prefers-reduced-motion: reduce)"/><img src="moving.webp"/></picture>.
// The source's media query decides which one shows, so the button only has to
// change that query. Without JavaScript the page still follows the reader's
// reduced-motion setting.
const MOVING = 'picture > img[src$=".webp"]';

function addButton(img) {
  const picture = img.parentElement;
  const still = picture.querySelector('source');
  if (!still || picture.dataset.pausable) return;
  picture.dataset.pausable = 'true';

  let playing = !window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  const button = document.createElement('button');
  button.type = 'button';
  button.className = 'moving-picture-button';

  const show = () => {
    still.media = playing ? 'not all' : 'all';
    button.textContent = playing ? 'Pause' : 'Play';
    button.setAttribute('aria-label', `${button.textContent} the moving picture: ${img.alt}`);
  };
  button.addEventListener('click', () => {
    playing = !playing;
    show();
  });
  show();
  picture.after(button);
}

export function onRouteDidUpdate() {
  document.querySelectorAll(MOVING).forEach(addButton);
}
