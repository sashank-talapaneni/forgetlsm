export function Placeholder({ title, what, prompt }: { title: string; what: string; prompt: string }) {
  return (
    <>
      <header className="screen-head">
        <h1>{title}</h1>
      </header>
      <section className="card placeholder">
        <p>{what}</p>
        <p className="muted">Not built yet: planned for {prompt}.</p>
      </section>
    </>
  );
}
